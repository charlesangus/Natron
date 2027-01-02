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
#include <cmath>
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
#include "Engine/Nodes/NativeKnobRepeat.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePathMapping.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDGraft.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/UndoRecorder.h"
#include "Engine/ViewIdx.h"

#include <pxr/usd/usdShade/materialBindingAPI.h>

NATRON_NAMESPACE_USING

namespace {
const char* const kSourceScene = "#usda 1.0\n"
                                 "def Xform \"geo\"\n{\n"
                                 "    def Sphere \"sphere\"\n    {\n"
                                 "        double radius = 3\n"
                                 "        rel friend = </geo/cube>\n"
                                 "        rel material:binding = </materials/mat>\n"
                                 "        def Xform \"child\"\n        {\n        }\n"
                                 "    }\n"
                                 "    def Cube \"cube\"\n    {\n    }\n"
                                 "}\n"
                                 "def Xform \"alt\"\n{\n"
                                 "    def Sphere \"sphere\"\n    {\n"
                                 "        double radius = 2\n"
                                 "        def Xform \"altChild\"\n        {\n        }\n"
                                 "    }\n"
                                 "}\n"
                                 "def Scope \"materials\"\n{\n    def Material \"mat\"\n    {\n    }\n}\n";

const char* const kMainScene = "#usda 1.0\n"
                               "def Xform \"keep\"\n{\n}\n"
                               "def Xform \"taken\"\n{\n"
                               "    def Xform \"sphere\"\n    {\n"
                               "        double radius = 5\n"
                               "        def Xform \"mainChild\"\n        {\n        }\n"
                               "    }\n"
                               "}\n";

template <typename KNOB>
KNOB*
getKnob(const NodePtr& node,
        const char* name)
{
    return dynamic_cast<KNOB*>(node->getKnobByName(name).get());
}

template <typename KNOB>
std::shared_ptr<KNOB>
rowKnob(const NodePtr& node,
        const char* stem,
        int row)
{
    return std::dynamic_pointer_cast<KNOB>(node->getKnobByName(NativeKnobRepeat::knobName(stem, row)));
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

double
radiusAt(const PXR_NS::UsdStageRefPtr& stage,
         const char* path)
{
    double radius = 0.;

    primAt(stage, path).GetAttribute(PXR_NS::TfToken("radius")).Get(&radius);

    return radius;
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

std::string
sampledScene(double timeCodesPerSecond,
             double start,
             double end,
             bool authorRange)
{
    std::string text = "#usda 1.0\n(\n    timeCodesPerSecond = " + std::to_string(timeCodesPerSecond) + "\n";
    if (authorRange) {
        text += "    startTimeCode = " + std::to_string(start) + "\n    endTimeCode = " + std::to_string(end) + "\n";
    }
    text += ")\ndef Xform \"geo\"\n{\n    def Sphere \"sphere\"\n    {\n"
            "        double radius.timeSamples = {\n"
            "            "
        + std::to_string(start) + ": 1,\n"
                                  "            "
        + std::to_string((start + end) / 2.) + ": 2,\n"
                                               "            "
        + std::to_string(end) + ": 3,\n"
                                "        }\n    }\n}\n";

    return text;
}

class USDGraftTest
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

    // The node's persistent message and its type, or an empty message without one.
    static QString messageOf(const NodePtr& node,
                             int* type)
    {
        QString message;

        *type = -1;
        if (node->hasPersistentMessage()) {
            node->getPersistentMessage(&message, type, false);
        }

        return message;
    }

    NodePtr reader(const char* name,
                   const char* fileName,
                   const char* text)
    {
        EXPECT_TRUE(_tmp.isValid());
        const QString path = _tmp.path() + QString::fromUtf8("/") + QString::fromUtf8(fileName);
        EXPECT_TRUE(writeFile(path, text));
        NodePtr result = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(bool(result));
        if (!result) {
            return result;
        }
        result->setScriptName(name);
        KnobFile* file = getKnob<KnobFile>(result, kUSDReadParamFile);
        EXPECT_TRUE(file != NULL);
        if (file) {
            file->setValue(path.toStdString());
        }

        return result;
    }

    // A USDGraft of a USDRead of kSourceScene onto one of kMainScene, with no row filled in.
    NodePtr graft()
    {
        NodePtr main = reader("Main1", "main.usda", kMainScene);
        NodePtr source = reader("Source1", "source.usda", kSourceScene);
        NodePtr result = createNode(QString::fromUtf8(PLUGINID_NATRON_USDGRAFT));
        EXPECT_TRUE(bool(result));
        if (!result || !main || !source) {
            return NodePtr();
        }
        result->setScriptName("Graft1");
        EXPECT_TRUE(result->connectInput(main, 0));
        EXPECT_TRUE(result->connectInput(source, 1));

        return result;
    }

    static void setCount(const NodePtr& node,
                         int count)
    {
        KnobInt* knob = getKnob<KnobInt>(node, kUSDGraftParamSourceCount);
        ASSERT_TRUE(knob != NULL);
        knob->setValue(count);
    }

    static void setRow(const NodePtr& node,
                       int row,
                       const char* sourcePath,
                       const char* destinationPath)
    {
        const KnobStringPtr source = rowKnob<KnobString>(node, kUSDGraftRowSourcePath, row);
        const KnobStringPtr destination = rowKnob<KnobString>(node, kUSDGraftRowDestinationPath, row);
        ASSERT_TRUE(bool(source)) << row;
        ASSERT_TRUE(bool(destination)) << row;
        source->setValue(std::string(sourcePath));
        destination->setValue(std::string(destinationPath));
    }

    static void setBool(const NodePtr& node,
                        const char* name,
                        bool value)
    {
        KnobBool* knob = getKnob<KnobBool>(node, name);
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    void press(const NodePtr& node,
               const char* stem,
               int row)
    {
        KnobButtonPtr button = rowKnob<KnobButton>(node, stem, row);
        ASSERT_TRUE(bool(button)) << stem << row;
        UndoStepGuard step(getApp(), "test");
        button->trigger();
    }

    // The time code of the first radius sample of /new/sphere after grafting /geo/sphere of
    // source into main under /new, with the given Frame Offset Mode and Frame Offset.
    double firstSample(const std::string& source,
                       const std::string& main,
                       USDGraft::FrameOffsetModeEnum mode,
                       double frameOffset)
    {
        const std::string number = std::to_string(_runs++);
        NodePtr mainNode = reader(("FMain" + number).c_str(), ("main" + number + ".usda").c_str(), main.c_str());
        NodePtr sourceNode = reader(("FSource" + number).c_str(), ("source" + number + ".usda").c_str(), source.c_str());
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDGRAFT));
        EXPECT_TRUE(bool(node));
        if (!node || !mainNode || !sourceNode) {
            return -1.;
        }
        node->setScriptName("FGraft" + number);
        EXPECT_TRUE(node->connectInput(mainNode, 0));
        EXPECT_TRUE(node->connectInput(sourceNode, 1));
        setRow(node, 1, "/geo/sphere", "new");
        KnobChoice* modeKnob = getKnob<KnobChoice>(node, kUSDGraftParamFrameOffsetMode);
        KnobDouble* offsetKnob = getKnob<KnobDouble>(node, kUSDGraftParamFrameOffset);
        EXPECT_TRUE(modeKnob != NULL);
        EXPECT_TRUE(offsetKnob != NULL);
        if (!modeKnob || !offsetKnob) {
            return -1.;
        }
        modeKnob->setValue((int)mode);
        offsetKnob->setValue(frameOffset);

        const PXR_NS::UsdStageRefPtr stage = composeNode(node);
        EXPECT_TRUE(bool(stage));
        if (!stage) {
            return -1.;
        }
        std::vector<double> times;
        primAt(stage, "/new/sphere").GetAttribute(PXR_NS::TfToken("radius")).GetTimeSamples(&times);
        EXPECT_EQ(3u, times.size());

        return times.empty() ? -1. : times.front();
    }

    // A USDGraft of source onto main, with row 1 grafting /parent/item under /dest and Keep
    // Position as given.
    NodePtr keepGraft(const std::string& source,
                      const std::string& main,
                      const char* sourcePath,
                      bool keep)
    {
        const std::string number = std::to_string(_runs++);
        NodePtr mainNode = reader(("KMain" + number).c_str(), ("kmain" + number + ".usda").c_str(), main.c_str());
        NodePtr sourceNode = reader(("KSource" + number).c_str(), ("ksource" + number + ".usda").c_str(), source.c_str());
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDGRAFT));
        EXPECT_TRUE(bool(node));
        if (!node || !mainNode || !sourceNode) {
            return NodePtr();
        }
        node->setScriptName("KGraft" + number);
        EXPECT_TRUE(node->connectInput(mainNode, 0));
        EXPECT_TRUE(node->connectInput(sourceNode, 1));
        setRow(node, 1, sourcePath, "dest");
        const KnobBoolPtr keepKnob = rowKnob<KnobBool>(node, kUSDGraftRowKeepPosition, 1);
        EXPECT_TRUE(bool(keepKnob));
        if (keepKnob) {
            keepKnob->setValue(keep);
        }

        return node;
    }

    // A USDGraft of source onto main, row 1 grafting /geo/item under /dest with Keep Material as
    // given.
    NodePtr materialGraft(const std::string& source,
                          const std::string& main,
                          bool keep)
    {
        NodePtr node = keepGraft(source, main, "/geo/item", false);
        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        const KnobBoolPtr keepKnob = rowKnob<KnobBool>(node, kUSDGraftRowKeepMaterial, 1);
        EXPECT_TRUE(bool(keepKnob));
        if (keepKnob) {
            keepKnob->setValue(keep);
        }

        return node;
    }

    static std::string boundMaterial(const PXR_NS::UsdStageRefPtr& stage,
                                     const char* path)
    {
        const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterialBindingAPI(primAt(stage, path)).ComputeBoundMaterial();

        return material ? material.GetPath().GetString() : std::string();
    }

    void setFrameRange(int first,
                       int last)
    {
        KnobInt* range = dynamic_cast<KnobInt*>(getApp()->getProject()->getKnobByName("frameRange").get());

        ASSERT_TRUE(range != NULL);
        range->setValue(first, ViewSpec::all(), 0);
        range->setValue(last, ViewSpec::all(), 1);
    }

    static double maxDifference(const PXR_NS::GfMatrix4d& a,
                                const PXR_NS::GfMatrix4d& b)
    {
        double most = 0.;

        for (int row = 0; row < 4; ++row) {
            for (int column = 0; column < 4; ++column) {
                most = std::max(most, std::abs(a[row][column] - b[row][column]));
            }
        }

        return most;
    }

    static PXR_NS::GfMatrix4d worldAt(const PXR_NS::UsdStageRefPtr& stage,
                                      const char* path,
                                      double time)
    {
        PXR_NS::UsdGeomXformCache cache { PXR_NS::UsdTimeCode(time) };

        return cache.GetLocalToWorldTransform(primAt(stage, path));
    }

    QTemporaryDir _tmp;
    int _runs = 0;
};

TEST_F(USDGraftTest, DestinationAsParentKeepsTheSourceName)
{
    NodePtr node = graft();
    ASSERT_TRUE(bool(node));
    setRow(node, 1, "/geo/sphere", "new/ball");

    const PXR_NS::UsdStageRefPtr stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim sphere = primAt(stage, "/new/ball/sphere");
    ASSERT_TRUE(sphere.IsValid());
    EXPECT_EQ(PXR_NS::TfToken("Sphere"), sphere.GetTypeName());
    EXPECT_EQ(3., radiusAt(stage, "/new/ball/sphere"));
    EXPECT_TRUE(primAt(stage, "/new/ball/sphere/child").IsValid());
    EXPECT_FALSE(primAt(stage, "/geo").IsValid());
    EXPECT_TRUE(primAt(stage, "/keep").IsValid());
    // The missing ancestors are created as Parent Type prims, defined.
    for (const char* parent : { "/new", "/new/ball" }) {
        const PXR_NS::UsdPrim prim = primAt(stage, parent);
        ASSERT_TRUE(prim.IsValid()) << parent;
        EXPECT_TRUE(prim.IsDefined()) << parent;
        EXPECT_EQ(PXR_NS::TfToken("Xform"), prim.GetTypeName()) << parent;
    }

    const ScenePathMapping* mapping = dynamic_cast<const ScenePathMapping*>(node->getEffectInstance().get());
    ASSERT_TRUE(mapping != NULL);
    EXPECT_EQ(std::string("/geo/sphere/child"), mapping->mapToInputPath(1, "/new/ball/sphere/child"));
    EXPECT_EQ(std::string(), mapping->mapToInputPath(0, "/new/ball/sphere/child"));
    EXPECT_EQ(std::string("/keep"), mapping->mapToInputPath(0, "/keep"));
    EXPECT_EQ(std::string(), mapping->mapToInputPath(1, "/keep"));
}

TEST_F(USDGraftTest, DestinationAsParentOffTakesTheDestination)
{
    NodePtr node = graft();
    ASSERT_TRUE(bool(node));
    setRow(node, 1, "/geo/sphere", "/new/ball");
    setBool(node, kUSDGraftParamDestinationAsParent, false);

    const PXR_NS::UsdStageRefPtr stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim ball = primAt(stage, "/new/ball");
    ASSERT_TRUE(ball.IsValid());
    EXPECT_EQ(PXR_NS::TfToken("Sphere"), ball.GetTypeName());
    EXPECT_TRUE(primAt(stage, "/new/ball/child").IsValid());
    EXPECT_FALSE(primAt(stage, "/new/ball/sphere").IsValid());
}

TEST_F(USDGraftTest, PrimPathTakesKindWhenCreated)
{
    NodePtr node = graft();
    ASSERT_TRUE(bool(node));
    KnobString* primPath = getKnob<KnobString>(node, kUSDGraftParamPrimPath);
    KnobChoice* kind = getKnob<KnobChoice>(node, kUSDGraftParamKind);
    ASSERT_TRUE(primPath != NULL);
    ASSERT_TRUE(kind != NULL);
    primPath->setValue(std::string("/asset"));
    kind->setValue((int)SceneOps::eKindChoiceComponent);
    setRow(node, 1, "/geo/sphere", "");

    const PXR_NS::UsdStageRefPtr stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(primAt(stage, "/asset/sphere").IsValid());
    PXR_NS::TfToken assetKind;
    EXPECT_TRUE(PXR_NS::UsdModelAPI(primAt(stage, "/asset")).GetKind(&assetKind));
    EXPECT_EQ(PXR_NS::KindTokens->component, assetKind);
}

TEST_F(USDGraftTest, MakeUniqueSuffixesASharedDestination)
{
    NodePtr node = graft();
    ASSERT_TRUE(bool(node));
    setCount(node, 2);
    setRow(node, 1, "/geo/sphere", "new");
    setRow(node, 2, "/alt/sphere", "new");
    setBool(node, kUSDGraftParamMakeUnique, true);

    const PXR_NS::UsdStageRefPtr stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(3., radiusAt(stage, "/new/sphere"));
    EXPECT_TRUE(primAt(stage, "/new/sphere/child").IsValid());
    EXPECT_FALSE(primAt(stage, "/new/sphere/altChild").IsValid());
    EXPECT_EQ(2., radiusAt(stage, "/new/sphere_1"));
    EXPECT_TRUE(primAt(stage, "/new/sphere_1/altChild").IsValid());

    const ScenePathMapping* mapping = dynamic_cast<const ScenePathMapping*>(node->getEffectInstance().get());
    ASSERT_TRUE(mapping != NULL);
    EXPECT_EQ(std::string("/alt/sphere/altChild"), mapping->mapToInputPath(1, "/new/sphere_1/altChild"));
}

TEST_F(USDGraftTest, WithoutMakeUniqueASharedDestinationComposes)
{
    NodePtr node = graft();
    ASSERT_TRUE(bool(node));
    setCount(node, 2);
    setRow(node, 1, "/geo/sphere", "new");
    setRow(node, 2, "/alt/sphere", "new");

    const PXR_NS::UsdStageRefPtr stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(primAt(stage, "/new/sphere/child").IsValid());
    EXPECT_TRUE(primAt(stage, "/new/sphere/altChild").IsValid());
    EXPECT_FALSE(primAt(stage, "/new/sphere_1").IsValid());
}

TEST_F(USDGraftTest, MainPrimsWinOrTakeTheSuffix)
{
    NodePtr node = graft();
    ASSERT_TRUE(bool(node));
    setRow(node, 1, "/geo/sphere", "taken");

    PXR_NS::UsdStageRefPtr stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(5., radiusAt(stage, "/taken/sphere"));
    EXPECT_EQ(PXR_NS::TfToken("Xform"), primAt(stage, "/taken/sphere").GetTypeName());
    EXPECT_TRUE(primAt(stage, "/taken/sphere/mainChild").IsValid());
    EXPECT_TRUE(primAt(stage, "/taken/sphere/child").IsValid());

    setBool(node, kUSDGraftParamMakeUnique, true);
    stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(primAt(stage, "/taken/sphere/child").IsValid());
    EXPECT_EQ(3., radiusAt(stage, "/taken/sphere_1"));
    EXPECT_TRUE(primAt(stage, "/taken/sphere_1/child").IsValid());
}

TEST_F(USDGraftTest, AComposedGraftMapsToBothInputs)
{
    NodePtr node = graft();
    ASSERT_TRUE(bool(node));
    setCount(node, 2);
    setRow(node, 1, "/geo/sphere", "taken");
    setRow(node, 2, "/alt/sphere", "new");

    ASSERT_TRUE(bool(composeNode(node)));
    const ScenePathMapping* mapping = dynamic_cast<const ScenePathMapping*>(node->getEffectInstance().get());
    ASSERT_TRUE(mapping != NULL);
    EXPECT_EQ(std::string("/taken/sphere/mainChild"), mapping->mapToInputPath(0, "/taken/sphere/mainChild"));
    EXPECT_EQ(std::string("/geo/sphere/child"), mapping->mapToInputPath(1, "/taken/sphere/child"));
    EXPECT_EQ(std::string(), mapping->mapToInputPath(0, "/new/sphere/altChild"));
    EXPECT_EQ(std::string("/alt/sphere/altChild"), mapping->mapToInputPath(1, "/new/sphere/altChild"));

    setBool(node, kUSDGraftParamMakeUnique, true);
    ASSERT_TRUE(bool(composeNode(node)));
    EXPECT_EQ(std::string(), mapping->mapToInputPath(0, "/taken/sphere_1/child"));
    EXPECT_EQ(std::string("/geo/sphere/child"), mapping->mapToInputPath(1, "/taken/sphere_1/child"));
}

TEST_F(USDGraftTest, MissingSourceWarnsAndGraftsNothing)
{
    NodePtr node = graft();
    ASSERT_TRUE(bool(node));
    setCount(node, 2);
    setRow(node, 1, "/geo/nothing", "new");
    setRow(node, 2, "/geo/cube", "other");

    const PXR_NS::UsdStageRefPtr stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(primAt(stage, "/new").IsValid());
    EXPECT_TRUE(primAt(stage, "/other/cube").IsValid());
    int type = -1;
    const QString message = messageOf(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("/geo/nothing"))) << message.toStdString();
}

TEST_F(USDGraftTest, DisabledAndBlankRowsGraftNothing)
{
    NodePtr node = graft();
    ASSERT_TRUE(bool(node));
    setCount(node, 2);
    setRow(node, 1, "/geo/sphere", "new");
    const KnobBoolPtr enable = rowKnob<KnobBool>(node, kUSDGraftRowEnable, 1);
    ASSERT_TRUE(bool(enable));
    enable->setValue(false);

    const PXR_NS::UsdStageRefPtr stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(primAt(stage, "/new").IsValid());
    EXPECT_TRUE(primAt(stage, "/taken/sphere").IsValid());
    EXPECT_FALSE(node->hasPersistentMessage());
}

TEST_F(USDGraftTest, LinkBetweenGraftsFollows)
{
    NodePtr node = graft();
    ASSERT_TRUE(bool(node));
    setCount(node, 2);
    setRow(node, 1, "/geo/sphere", "new");
    setRow(node, 2, "/geo/cube", "other");

    const PXR_NS::UsdStageRefPtr stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::SdfPathVector friends = targetsOf(stage, "/new/sphere", "friend");
    ASSERT_EQ(1u, friends.size());
    EXPECT_EQ(PXR_NS::SdfPath("/other/cube"), friends[0]);
}

TEST_F(USDGraftTest, UnmappedLinkWarns)
{
    NodePtr node = graft();
    ASSERT_TRUE(bool(node));
    setRow(node, 1, "/geo/sphere", "new");

    const PXR_NS::UsdStageRefPtr stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(targetsOf(stage, "/new/sphere", "friend").empty());
    int type = -1;
    const QString message = messageOf(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("/geo/cube"))) << message.toStdString();
}

TEST_F(USDGraftTest, BindingIntoMaterialsIsCarried)
{
    NodePtr node = graft();
    ASSERT_TRUE(bool(node));
    setRow(node, 1, "/geo/sphere", "new");

    const PXR_NS::UsdStageRefPtr stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::SdfPathVector bindings = targetsOf(stage, "/new/sphere", "material:binding");
    ASSERT_EQ(1u, bindings.size());
    EXPECT_EQ(PXR_NS::SdfPath("/materials/mat"), bindings[0]);
    EXPECT_TRUE(primAt(stage, "/materials/mat").IsValid());

    const ScenePathMapping* mapping = dynamic_cast<const ScenePathMapping*>(node->getEffectInstance().get());
    ASSERT_TRUE(mapping != NULL);
    EXPECT_EQ(std::string("/materials/mat"), mapping->mapToInputPath(0, "/materials/mat"));
    EXPECT_EQ(std::string("/materials/mat"), mapping->mapToInputPath(1, "/materials/mat"));
}

TEST_F(USDGraftTest, UnconnectedSourcePassesMainThrough)
{
    NodePtr main = reader("Main1", "main.usda", kMainScene);
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDGRAFT));
    ASSERT_TRUE(bool(main));
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(node->connectInput(main, 0));
    setRow(node, 1, "/geo/sphere", "new");

    const PXR_NS::UsdStageRefPtr stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(primAt(stage, "/new").IsValid());
    EXPECT_TRUE(primAt(stage, "/taken/sphere").IsValid());
    EXPECT_FALSE(node->hasPersistentMessage());
}

TEST_F(USDGraftTest, AddAfterAndRemoveShiftRows)
{
    NodePtr node = graft();
    ASSERT_TRUE(bool(node));
    setCount(node, 3);
    setRow(node, 1, "/geo/sphere", "a");
    setRow(node, 2, "/geo/cube", "b");
    setRow(node, 3, "/alt/sphere", "c");
    KnobInt* count = getKnob<KnobInt>(node, kUSDGraftParamSourceCount);
    ASSERT_TRUE(count != NULL);

    press(node, "addAfter", 1);
    EXPECT_EQ(4, count->getValue());
    const char* const sources[] = { "/geo/sphere", "", "/geo/cube", "/alt/sphere" };
    const char* const destinations[] = { "a", "", "b", "c" };
    for (int row = 1; row <= 4; ++row) {
        const KnobStringPtr source = rowKnob<KnobString>(node, kUSDGraftRowSourcePath, row);
        const KnobStringPtr destination = rowKnob<KnobString>(node, kUSDGraftRowDestinationPath, row);
        const KnobBoolPtr enable = rowKnob<KnobBool>(node, kUSDGraftRowEnable, row);
        ASSERT_TRUE(bool(source)) << row;
        ASSERT_TRUE(bool(destination)) << row;
        ASSERT_TRUE(bool(enable)) << row;
        EXPECT_EQ(std::string(sources[row - 1]), source->getValue()) << row;
        EXPECT_EQ(std::string(destinations[row - 1]), destination->getValue()) << row;
        EXPECT_TRUE(enable->getValue()) << row;
    }

    press(node, "remove", 3);
    EXPECT_EQ(3, count->getValue());
    EXPECT_FALSE(bool(rowKnob<KnobString>(node, kUSDGraftRowSourcePath, 4)));
    const char* const remaining[] = { "/geo/sphere", "", "/alt/sphere" };
    for (int row = 1; row <= 3; ++row) {
        const KnobStringPtr source = rowKnob<KnobString>(node, kUSDGraftRowSourcePath, row);
        ASSERT_TRUE(bool(source)) << row;
        EXPECT_EQ(std::string(remaining[row - 1]), source->getValue()) << row;
    }
    const KnobStringPtr third = rowKnob<KnobString>(node, kUSDGraftRowDestinationPath, 3);
    ASSERT_TRUE(bool(third));
    EXPECT_EQ(std::string("c"), third->getValue());

    // The blank second row grafts nothing; the others graft where their rows say.
    const PXR_NS::UsdStageRefPtr stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(primAt(stage, "/a/sphere").IsValid());
    EXPECT_TRUE(primAt(stage, "/c/sphere/altChild").IsValid());
    EXPECT_FALSE(primAt(stage, "/b").IsValid());
}

// The project runs at 24 fps and every scene at 24 time codes per second, so a frame is a time code.
TEST_F(USDGraftTest, FrameOffsetModesMoveTheFirstSample)
{
    ASSERT_EQ(24., getApp()->getProject()->getProjectFrameRate());
    const std::string source = sampledScene(24., 100., 200., true);
    const std::string main = sampledScene(24., 200., 300., true);

    // Source starts at 100 and Main at 200.
    EXPECT_EQ(100., firstSample(source, main, USDGraft::eFrameOffsetModeOffset, 0.));
    EXPECT_EQ(200., firstSample(source, main, USDGraft::eFrameOffsetModeMatchStartTimes, 0.));
    // Match Start Times ignores Frame Offset.
    EXPECT_EQ(200., firstSample(source, main, USDGraft::eFrameOffsetModeMatchStartTimes, 7.));
    EXPECT_EQ(90., firstSample(source, main, USDGraft::eFrameOffsetModeOffset, -10.));
    EXPECT_EQ(205., firstSample(source, main, USDGraft::eFrameOffsetModeMatchAndOffset, 5.));
}

TEST_F(USDGraftTest, MatchStartTimesFallsBackToTheFirstSample)
{
    ASSERT_EQ(24., getApp()->getProject()->getProjectFrameRate());
    // Source authors no start time code, so its first sample, 100, is its start.
    const std::string source = sampledScene(24., 100., 200., false);
    const std::string main = sampledScene(24., 200., 300., true);

    EXPECT_EQ(200., firstSample(source, main, USDGraft::eFrameOffsetModeMatchStartTimes, 0.));
}

// Source runs at 24 time codes per second and Main at 48, with the project at 24 fps. Source's
// samples at 100 to 200 are at 200 to 400 in Main's time codes, a reference scaling them by
// 48 / 24 by itself, so the offset adds no scale. A frame is 48 / 24 = 2 Main time codes.
TEST_F(USDGraftTest, FrameOffsetsConvertBetweenTimeCodesPerSecond)
{
    ASSERT_EQ(24., getApp()->getProject()->getProjectFrameRate());
    const std::string source = sampledScene(24., 100., 200., true);
    const std::string main = sampledScene(48., 300., 400., true);

    EXPECT_EQ(200., firstSample(source, main, USDGraft::eFrameOffsetModeOffset, 0.));
    // Main starts at 300 and Source at 100 * 2 = 200, so the shift is 100.
    EXPECT_EQ(300., firstSample(source, main, USDGraft::eFrameOffsetModeMatchStartTimes, 0.));
    // 10 frames are 20 Main time codes: 200 + 20.
    EXPECT_EQ(220., firstSample(source, main, USDGraft::eFrameOffsetModeOffset, 10.));
    // 300 + 5 * 2.
    EXPECT_EQ(310., firstSample(source, main, USDGraft::eFrameOffsetModeMatchAndOffset, 5.));
}

namespace {
const char* const kKeepSource = "#usda 1.0\n(\n    timeCodesPerSecond = 24\n)\n"
                                "def Xform \"parent\"\n{\n"
                                "    double3 xformOp:translate = (3, -2, 5)\n"
                                "    float3 xformOp:rotateXYZ = (20, 35, -50)\n"
                                "    uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:rotateXYZ\"]\n"
                                "    def Xform \"item\"\n    {\n"
                                "        double3 xformOp:translate = (1, 2, 3)\n"
                                "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                "    }\n}\n";

const char* const kKeepMain = "#usda 1.0\n(\n    timeCodesPerSecond = 24\n)\n"
                              "def Xform \"dest\"\n{\n"
                              "    double3 xformOp:scale = (2, 3, 4)\n"
                              "    double3 xformOp:translate = (7, 1, -4)\n"
                              "    uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:scale\"]\n}\n";

const char* const kAnimatedKeepSource = "#usda 1.0\n(\n    timeCodesPerSecond = 24\n)\n"
                                        "def Xform \"parent\"\n{\n"
                                        "    double3 xformOp:translate.timeSamples = {\n"
                                        "        1: (0, 0, 0),\n        2: (4, 1, -2),\n        3: (9, 5, 6),\n    }\n"
                                        "    float3 xformOp:rotateXYZ = (10, 20, 30)\n"
                                        "    uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:rotateXYZ\"]\n"
                                        "    def Xform \"item\"\n    {\n"
                                        "        double3 xformOp:translate = (1, 2, 3)\n"
                                        "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                        "    }\n}\n";
} // anonymous namespace

TEST_F(USDGraftTest, KeepPositionMatchesTheSourceWorldMatrix)
{
    NodePtr node = keepGraft(kKeepSource, kKeepMain, "/parent/item", true);
    ASSERT_TRUE(bool(node));

    const PXR_NS::UsdStageRefPtr stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdStageRefPtr source = SceneOps::compose([&]() {
        ScenePayload payload;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node->getInput(1), &payload, &error)) << error;

        return payload;
    }());
    ASSERT_TRUE(bool(source));
    ASSERT_TRUE(primAt(stage, "/dest/item").IsValid());

    EXPECT_GT(maxDifference(worldAt(stage, "/dest/item", 1.), PXR_NS::GfMatrix4d(1.)), 1.);
    EXPECT_LT(maxDifference(worldAt(stage, "/dest/item", 1.), worldAt(source, "/parent/item", 1.)), 1e-9);

    PXR_NS::VtTokenArray order;
    PXR_NS::UsdGeomXformable(primAt(stage, "/dest/item")).GetXformOpOrderAttr().Get(&order);
    ASSERT_EQ(2u, order.size());
    EXPECT_EQ(PXR_NS::TfToken("xformOp:transform:graftKeep"), order[0]);
    EXPECT_EQ(PXR_NS::TfToken("xformOp:translate"), order[1]);
}

TEST_F(USDGraftTest, KeepPositionFollowsAnAnimatedSourceParent)
{
    setFrameRange(1, 3);
    NodePtr node = keepGraft(kAnimatedKeepSource, kKeepMain, "/parent/item", true);
    ASSERT_TRUE(bool(node));

    const PXR_NS::UsdStageRefPtr stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    ScenePayload sourcePayload;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node->getInput(1), &sourcePayload, &error)) << error;
    const PXR_NS::UsdStageRefPtr source = SceneOps::compose(sourcePayload);
    ASSERT_TRUE(bool(source));

    for (double time : { 1., 2., 3. }) {
        EXPECT_LT(maxDifference(worldAt(stage, "/dest/item", time), worldAt(source, "/parent/item", time)), 1e-9) << time;
    }
    EXPECT_GT(maxDifference(worldAt(stage, "/dest/item", 1.), worldAt(stage, "/dest/item", 3.)), 1.);
}

namespace {
const char* const kNestedKeepSource = "#usda 1.0\n(\n    timeCodesPerSecond = 24\n)\n"
                                      "def Xform \"parent\"\n{\n"
                                      "    double3 xformOp:translate = (3, -2, 5)\n"
                                      "    float3 xformOp:rotateXYZ = (20, 35, -50)\n"
                                      "    uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:rotateXYZ\"]\n"
                                      "    def Xform \"item\"\n    {\n"
                                      "        double3 xformOp:translate = (1, 2, 3)\n"
                                      "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                      "    }\n}\n"
                                      "def Xform \"other\"\n{\n"
                                      "    double3 xformOp:translate = (-6, 4, 2)\n"
                                      "    double3 xformOp:scale = (1.5, 0.5, 2)\n"
                                      "    uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:scale\"]\n"
                                      "    def Xform \"inner\"\n    {\n"
                                      "        double3 xformOp:translate = (2, 0, -1)\n"
                                      "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                      "    }\n}\n";

const char* const kComposedKeepMain = "#usda 1.0\n(\n    timeCodesPerSecond = 24\n)\n"
                                      "def Xform \"dest\"\n{\n"
                                      "    double3 xformOp:translate = (7, 1, -4)\n"
                                      "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                      "    def Xform \"item\"\n    {\n"
                                      "        double3 xformOp:scale = (2, 2, 2)\n"
                                      "        uniform token[] xformOpOrder = [\"xformOp:scale\"]\n"
                                      "    }\n}\n";

const char* const kKeepMain48 = "#usda 1.0\n(\n    timeCodesPerSecond = 48\n)\n"
                                "def Xform \"dest\"\n{\n"
                                "    double3 xformOp:scale = (2, 3, 4)\n"
                                "    double3 xformOp:translate = (7, 1, -4)\n"
                                "    uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:scale\"]\n}\n";
} // anonymous namespace

TEST_F(USDGraftTest, KeepPositionUnderAnotherRowsGraft)
{
    NodePtr node = keepGraft(kNestedKeepSource, kKeepMain, "/parent/item", true);
    ASSERT_TRUE(bool(node));
    setCount(node, 2);
    setRow(node, 2, "/other/inner", "dest/item");
    const KnobBoolPtr keepKnob = rowKnob<KnobBool>(node, kUSDGraftRowKeepPosition, 2);
    ASSERT_TRUE(bool(keepKnob));
    keepKnob->setValue(true);

    const PXR_NS::UsdStageRefPtr stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    ScenePayload sourcePayload;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node->getInput(1), &sourcePayload, &error)) << error;
    const PXR_NS::UsdStageRefPtr source = SceneOps::compose(sourcePayload);
    ASSERT_TRUE(bool(source));
    ASSERT_TRUE(primAt(stage, "/dest/item/inner").IsValid());

    EXPECT_LT(maxDifference(worldAt(stage, "/dest/item", 1.), worldAt(source, "/parent/item", 1.)), 1e-9);
    EXPECT_LT(maxDifference(worldAt(stage, "/dest/item/inner", 1.), worldAt(source, "/other/inner", 1.)), 1e-9);
}

TEST_F(USDGraftTest, KeepPositionKeepsMainsOpOrderOnAComposedPrim)
{
    NodePtr node = keepGraft(kKeepSource, kComposedKeepMain, "/parent/item", true);
    ASSERT_TRUE(bool(node));

    const PXR_NS::UsdStageRefPtr stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    ScenePayload sourcePayload;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node->getInput(1), &sourcePayload, &error)) << error;
    const PXR_NS::UsdStageRefPtr source = SceneOps::compose(sourcePayload);
    ASSERT_TRUE(bool(source));

    PXR_NS::VtTokenArray order;
    PXR_NS::UsdGeomXformable(primAt(stage, "/dest/item")).GetXformOpOrderAttr().Get(&order);
    ASSERT_EQ(2u, order.size());
    EXPECT_EQ(PXR_NS::TfToken("xformOp:transform:graftKeep"), order[0]);
    EXPECT_EQ(PXR_NS::TfToken("xformOp:scale"), order[1]);
    PXR_NS::GfMatrix4d scale;
    scale.SetScale(2.);
    EXPECT_LT(maxDifference(worldAt(stage, "/dest/item", 1.), scale * worldAt(source, "/parent", 1.)), 1e-9);
}

TEST_F(USDGraftTest, KeepPositionFollowsAnOffsetSourceAcrossTimeCodesPerSecond)
{
    setFrameRange(11, 13);
    NodePtr node = keepGraft(kAnimatedKeepSource, kKeepMain48, "/parent/item", true);
    ASSERT_TRUE(bool(node));
    KnobDouble* offsetKnob = getKnob<KnobDouble>(node, kUSDGraftParamFrameOffset);
    ASSERT_TRUE(offsetKnob != NULL);
    offsetKnob->setValue(10.);
    // The whole parent, grafted where Main has no transform, shows how USD maps Source's time
    // onto Main's through the same offset, so it tells where the kept item must be.
    setCount(node, 2);
    setRow(node, 2, "/parent", "ref");

    const PXR_NS::UsdStageRefPtr stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    std::vector<double> times;
    primAt(stage, "/dest/item").GetAttribute(PXR_NS::TfToken("xformOp:transform:graftKeep")).GetTimeSamples(&times);
    ASSERT_EQ(3u, times.size());
    for (double time : times) {
        EXPECT_LT(maxDifference(worldAt(stage, "/dest/item", time), worldAt(stage, "/ref/parent/item", time)), 1e-9) << time;
    }
    EXPECT_GT(maxDifference(worldAt(stage, "/dest/item", times.front()), worldAt(stage, "/dest/item", times.back())), 1.);
}

TEST_F(USDGraftTest, KeepPositionOffAuthorsNoOp)
{
    NodePtr node = keepGraft(kKeepSource, kKeepMain, "/parent/item", false);
    ASSERT_TRUE(bool(node));

    const PXR_NS::UsdStageRefPtr stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    ASSERT_TRUE(primAt(stage, "/dest/item").IsValid());
    EXPECT_FALSE(primAt(stage, "/dest/item").GetAttribute(PXR_NS::TfToken("xformOp:transform:graftKeep")).IsValid());
    PXR_NS::VtTokenArray order;
    PXR_NS::UsdGeomXformable(primAt(stage, "/dest/item")).GetXformOpOrderAttr().Get(&order);
    ASSERT_EQ(1u, order.size());
    EXPECT_EQ(PXR_NS::TfToken("xformOp:translate"), order[0]);
}

TEST_F(USDGraftTest, KeepPositionWarnsOnANonTransformablePrim)
{
    const std::string source = "#usda 1.0\ndef Scope \"parent\"\n{\n    def Scope \"item\"\n    {\n    }\n}\n";
    NodePtr node = keepGraft(source, kKeepMain, "/parent/item", true);
    ASSERT_TRUE(bool(node));

    const PXR_NS::UsdStageRefPtr stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    ASSERT_TRUE(primAt(stage, "/dest/item").IsValid());
    EXPECT_FALSE(primAt(stage, "/dest/item").GetAttribute(PXR_NS::TfToken("xformOp:transform:graftKeep")).IsValid());
    int type = -1;
    EXPECT_FALSE(messageOf(node, &type).isEmpty());
    EXPECT_EQ((int)eMessageTypeWarning, type);
}

namespace {
const char* const kMaterialSource = "#usda 1.0\n"
                                    "def Scope \"materials\"\n{\n"
                                    "    def Material \"Red\"\n    {\n    }\n}\n"
                                    "def Scope \"outside\"\n{\n"
                                    "    def Material \"Green\"\n    {\n    }\n}\n"
                                    "def Xform \"geo\" (\n    prepend apiSchemas = [\"MaterialBindingAPI\"]\n)\n{\n"
                                    "    rel material:binding = </%1>\n"
                                    "    def Xform \"item\"\n    {\n    }\n}\n";

std::string
materialSource(const char* material)
{
    std::string text = kMaterialSource;
    text.replace(text.find("%1"), 2, material);

    return text;
}

const char* const kMaterialMain = "#usda 1.0\n"
                                  "def Scope \"materials\"\n{\n"
                                  "    def Material \"Blue\"\n    {\n    }\n}\n"
                                  "def Xform \"dest\" (\n    prepend apiSchemas = [\"MaterialBindingAPI\"]\n)\n{\n"
                                  "    rel material:binding = </materials/Blue>\n}\n";

const char* const kPlainMain = "#usda 1.0\ndef Xform \"dest\"\n{\n}\n";
} // anonymous namespace

TEST_F(USDGraftTest, KeepMaterialCarriesAnInheritedMaterialsScopeBinding)
{
    NodePtr node = materialGraft(materialSource("materials/Red"), kMaterialMain, true);
    ASSERT_TRUE(bool(node));

    const PXR_NS::UsdStageRefPtr stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    ASSERT_TRUE(primAt(stage, "/dest/item").IsValid());
    EXPECT_EQ("/materials/Red", boundMaterial(stage, "/dest/item"));
    EXPECT_TRUE(primAt(stage, "/materials/Red").IsValid());
    EXPECT_TRUE(primAt(stage, "/materials/Blue").IsValid());
    EXPECT_EQ("/materials/Blue", boundMaterial(stage, "/dest"));
    int type = -1;
    EXPECT_TRUE(messageOf(node, &type).isEmpty());
}

TEST_F(USDGraftTest, KeepMaterialOffFallsBackToMainsAncestorBinding)
{
    NodePtr node = materialGraft(materialSource("materials/Red"), kMaterialMain, false);
    ASSERT_TRUE(bool(node));

    const PXR_NS::UsdStageRefPtr stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    ASSERT_TRUE(primAt(stage, "/dest/item").IsValid());
    EXPECT_EQ("/materials/Blue", boundMaterial(stage, "/dest/item"));
    EXPECT_FALSE(primAt(stage, "/materials/Red").IsValid());

    NodePtr plain = materialGraft(materialSource("materials/Red"), kPlainMain, false);
    ASSERT_TRUE(bool(plain));
    const PXR_NS::UsdStageRefPtr plainStage = composeNode(plain);
    ASSERT_TRUE(bool(plainStage));
    EXPECT_EQ("", boundMaterial(plainStage, "/dest/item"));
}

TEST_F(USDGraftTest, KeepMaterialOutsideTheScopeAndGraftsWarnsAndBindsNothing)
{
    NodePtr node = materialGraft(materialSource("outside/Green"), kPlainMain, true);
    ASSERT_TRUE(bool(node));

    const PXR_NS::UsdStageRefPtr stage = composeNode(node);
    ASSERT_TRUE(bool(stage));
    ASSERT_TRUE(primAt(stage, "/dest/item").IsValid());
    EXPECT_EQ("", boundMaterial(stage, "/dest/item"));
    int type = -1;
    const QString message = messageOf(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("Source 1")));
    EXPECT_TRUE(message.contains(QString::fromUtf8("/geo/item")));
    EXPECT_TRUE(message.contains(QString::fromUtf8("/outside/Green")));
}

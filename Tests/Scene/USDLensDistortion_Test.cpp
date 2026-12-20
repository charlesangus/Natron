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
#include "Engine/Nodes/Scene/SceneLens.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneSchemas.h"
#include "Engine/Nodes/Scene/USDLensDistortion.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Transform/LensDistortion.h"
#include "Engine/Nodes/Transform/LensModelParams.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
// Three cameras, the first listing a lens, the third holding one as a child only, and a prim that is not a camera.
const char* const kTwoCameras = "#usda 1.0\n"
                                "def Xform \"World\"\n{\n"
                                "    def Camera \"CamA\"\n    {\n"
                                "        rel natron:lenses = </World/CamA/plate>\n"
                                "        def NatronLens \"plate\"\n        {\n"
                                "            uniform token model = \"nuke\"\n"
                                "        }\n"
                                "    }\n"
                                "    def Camera \"CamB\"\n    {\n    }\n"
                                "    def Camera \"CamC\"\n    {\n"
                                "        def NatronLens \"plate\" {}\n"
                                "    }\n"
                                "    def Xform \"Rig\"\n    {\n    }\n"
                                "}\n";

const PXR_NS::SdfPath kCamA("/World/CamA");
const PXR_NS::SdfPath kCamB("/World/CamB");
const PXR_NS::SdfPath kCamC("/World/CamC");

template <typename KNOB>
std::shared_ptr<KNOB>
getKnob(const NodePtr& node,
        const std::string& name)
{
    return std::dynamic_pointer_cast<KNOB>(node->getKnobByName(name));
}

SceneLens::LensChoice
choiceOf(SceneLens::LensChoice::Kind kind,
         const std::string& name = std::string())
{
    SceneLens::LensChoice choice;
    choice.kind = kind;
    choice.name = name;

    return choice;
}

std::vector<std::string>
candidatePaths(const PXR_NS::UsdStageRefPtr& stage,
               const PXR_NS::SdfPath& camera)
{
    std::vector<std::string> paths;
    for (const PXR_NS::UsdPrim& lens : SceneLens::candidates(stage->GetPrimAtPath(camera))) {
        paths.push_back(lens.GetPath().GetString());
    }

    return paths;
}
} // anonymous namespace

class USDLensDistortionTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ASSERT_TRUE(SceneSchemas::registerLensSchema(nullptr));
        ASSERT_TRUE(_dir.isValid());
        _path = _dir.filePath(QString::fromUtf8("cameras.usda"));
        QFile f(_path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(kTwoCameras);
    }

    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    static EffectInstance::RenderRoIRetCode evaluate(const NodePtr& node,
                                                     ScenePayload* payload)
    {
        std::string error;

        return node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), payload, &error);
    }

    NodePtr createReader()
    {
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(bool(reader));
        if (reader) {
            KnobFilePtr file = getKnob<KnobFile>(reader, kUSDReadParamFile);
            EXPECT_TRUE(bool(file));
            if (file) {
                file->setValue(_path.toStdString());
            }
        }

        return reader;
    }

    // A USDLensDistortion over input, selecting pattern, with K1 at k1.
    NodePtr createLens(const NodePtr& input,
                       const std::string& pattern,
                       const std::string& addToLenses,
                       double k1)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLENSDISTORTION));
        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        KnobStringPtr patternKnob = getKnob<KnobString>(node, kUSDLensDistortionParamPrimPattern);
        KnobChoicePtr addKnob = getKnob<KnobChoice>(node, kUSDLensDistortionParamAddToLenses);
        KnobDoublePtr k1Knob = getKnob<KnobDouble>(node, kLensDistortionParamK1);
        EXPECT_TRUE(bool(patternKnob));
        EXPECT_TRUE(bool(addKnob));
        EXPECT_TRUE(bool(k1Knob));
        if (patternKnob) {
            patternKnob->setValue(pattern);
        }
        if (addKnob) {
            addKnob->setValueFromID(addToLenses, 0);
        }
        if (k1Knob) {
            k1Knob->setValue(k1);
        }
        if (input) {
            EXPECT_TRUE(node->connectInput(input, 0));
        }

        return node;
    }

    QTemporaryDir _dir;
    QString _path;
};

TEST_F(USDLensDistortionTest, APatternMatchingBothCamerasAuthorsALensOnEach)
{
    NodePtr reader = createReader();
    ASSERT_TRUE(bool(reader));
    NodePtr node = createLens(reader, "/World/*", "append", 0.125);
    ASSERT_TRUE(bool(node));

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));

    for (const PXR_NS::SdfPath& camera : { kCamA, kCamB }) {
        SceneLens::LensSample sample;
        std::string warning;
        std::string error;
        ASSERT_TRUE(SceneLens::resolve(stage, camera, choiceOf(SceneLens::LensChoice::eKindNamed, "lens"), PXR_NS::UsdTimeCode(1.), &sample, &warning, &error)) << error;
        ASSERT_TRUE(sample.active) << camera.GetString();
        EXPECT_EQ(camera.AppendChild(PXR_NS::TfToken("lens")), sample.lens);
        EXPECT_EQ(LensModels::eModelNuke, sample.model);
        EXPECT_NEAR(0.125, sample.params[LensModelParams::eParamK1][0], 1e-6);
    }
    const PXR_NS::SdfLayerRefPtr layer = payload.getImpl() ? payload.getImpl()->top.layer : PXR_NS::SdfLayerRefPtr();
    ASSERT_TRUE(bool(layer));
    EXPECT_FALSE(bool(layer->GetPrimAtPath(PXR_NS::SdfPath("/World/Rig"))));
}

TEST_F(USDLensDistortionTest, AppendKeepsTheExistingLensFirstAndReplaceDropsIt)
{
    NodePtr reader = createReader();
    ASSERT_TRUE(bool(reader));
    NodePtr node = createLens(reader, "/World/CamA", "append", 0.25);
    ASSERT_TRUE(bool(node));

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const std::vector<std::string> appended = { "/World/CamA/plate", "/World/CamA/lens" };
    EXPECT_EQ(appended, candidatePaths(stage, kCamA));
    SceneLens::LensSample sample;
    std::string warning;
    std::string error;
    ASSERT_TRUE(SceneLens::resolve(stage, kCamA, choiceOf(SceneLens::LensChoice::eKindDefault), PXR_NS::UsdTimeCode(1.), &sample, &warning, &error)) << error;
    EXPECT_EQ(kCamA.AppendChild(PXR_NS::TfToken("plate")), sample.lens);

    getKnob<KnobChoice>(node, kUSDLensDistortionParamAddToLenses)->setValueFromID("replace", 0);
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const std::vector<std::string> replaced = { "/World/CamA/lens" };
    EXPECT_EQ(replaced, candidatePaths(stage, kCamA));
}

TEST_F(USDLensDistortionTest, AppendKeepsChildLensesFirstWhenNoRelationIsAuthored)
{
    NodePtr reader = createReader();
    ASSERT_TRUE(bool(reader));
    NodePtr node = createLens(reader, "/World/CamC", "append", 0.25);
    ASSERT_TRUE(bool(node));

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const std::vector<std::string> appended = { "/World/CamC/plate", "/World/CamC/lens" };
    EXPECT_EQ(appended, candidatePaths(stage, kCamC));
}

TEST_F(USDLensDistortionTest, APatternMatchingNothingPassesTheSceneThrough)
{
    NodePtr reader = createReader();
    ASSERT_TRUE(bool(reader));
    NodePtr node = createLens(reader, "/World/Nothing", "append", 0.125);
    ASSERT_TRUE(bool(node));

    ScenePayload input;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(reader, &input));
    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_TRUE(payload.isSameStack(input));
    ASSERT_TRUE(node->hasPersistentMessage());
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
}

TEST_F(USDLensDistortionTest, CopyFromLensDistortionCopiesKeysAndTheResolvedLensMatches)
{
    NodePtr source = createNode(QString::fromUtf8(PLUGINID_NATRON_LENSDISTORTION));
    ASSERT_TRUE(bool(source));
    KnobDoublePtr srcK1 = getKnob<KnobDouble>(source, kLensDistortionParamK1);
    KnobDoublePtr srcCenter = getKnob<KnobDouble>(source, kLensDistortionParamCenter);
    ASSERT_TRUE(bool(srcK1));
    ASSERT_TRUE(bool(srcCenter));
    srcK1->setValueAtTime(1., 0.1, ViewSpec::all(), 0);
    srcK1->setValueAtTime(11., 0.5, ViewSpec::all(), 0);
    srcCenter->setValue(0.25, ViewSpec::all(), 0);
    srcCenter->setValue(-0.125, ViewSpec::all(), 1);

    NodePtr reader = createReader();
    ASSERT_TRUE(bool(reader));
    NodePtr node = createLens(reader, "/World/CamB", "append", 0.);
    ASSERT_TRUE(bool(node));
    KnobChoicePtr sourceNode = getKnob<KnobChoice>(node, kUSDLensDistortionParamSourceNode);
    KnobButtonPtr copy = getKnob<KnobButton>(node, kUSDLensDistortionParamCopyFromLensDistortion);
    ASSERT_TRUE(bool(sourceNode));
    ASSERT_TRUE(bool(copy));
    sourceNode->setValueFromID(source->getScriptName_mt_safe(), 0);
    ASSERT_EQ(source->getScriptName_mt_safe(), sourceNode->getActiveEntry().id);
    copy->trigger();

    KnobDoublePtr k1 = getKnob<KnobDouble>(node, kLensDistortionParamK1);
    KnobDoublePtr center = getKnob<KnobDouble>(node, kLensDistortionParamCenter);
    ASSERT_TRUE(bool(k1));
    ASSERT_TRUE(bool(center));
    EXPECT_TRUE(k1->isAnimated(0));
    for (const double time : { 1., 4.5, 11. }) {
        EXPECT_DOUBLE_EQ(srcK1->getValueAtTime(time, 0), k1->getValueAtTime(time, 0));
    }
    EXPECT_DOUBLE_EQ(0.25, center->getValue(0));
    EXPECT_DOUBLE_EQ(-0.125, center->getValue(1));

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    for (const double time : { 3., 4.5, 8. }) {
        SceneLens::LensSample sample;
        std::string warning;
        std::string error;
        ASSERT_TRUE(SceneLens::resolve(stage, kCamB, choiceOf(SceneLens::LensChoice::eKindNamed, "lens"), PXR_NS::UsdTimeCode(time), &sample, &warning, &error)) << error;
        ASSERT_TRUE(sample.active);
        EXPECT_NEAR(srcK1->getValueAtTime(time, 0), sample.params[LensModelParams::eParamK1][0], 1e-6) << time;
        EXPECT_NEAR(0.25, sample.params[LensModelParams::eParamCenter][0], 1e-6);
        EXPECT_NEAR(-0.125, sample.params[LensModelParams::eParamCenter][1], 1e-6);
    }
}

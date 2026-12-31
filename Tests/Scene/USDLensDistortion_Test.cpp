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

#include <functional>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneLens.h"
#include "Engine/Nodes/Scene/SceneLensMaps.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneSchemas.h"
#include "Engine/Nodes/Scene/USDLensDistortion.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDWrite.h"
#include "Engine/Nodes/Transform/LensDistortion.h"
#include "Engine/Nodes/Transform/LensModelParams.h"
#include "Engine/Project.h"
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

TEST_F(USDLensDistortionTest, AnAnimatedLensParameterResolvesAtTwoTimes)
{
    NodePtr reader = createReader();
    ASSERT_TRUE(bool(reader));
    NodePtr node = createLens(reader, "/World/CamB", "replace", 0.);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr k1 = getKnob<KnobDouble>(node, kLensDistortionParamK1);
    KnobDoublePtr k2 = getKnob<KnobDouble>(node, kLensDistortionParamK2);
    ASSERT_TRUE(k1 && k2);
    k1->setValueAtTime(1., 0.125, ViewSpec::all(), 0);
    k1->setValueAtTime(11., 0.25, ViewSpec::all(), 0);
    k2->setValue(-0.0625);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const std::vector<std::string> expected = { "/World/CamB/lens" };
    EXPECT_EQ(expected, candidatePaths(stage, kCamB));

    SceneLens::LensSample first;
    SceneLens::LensSample last;
    std::string warning;
    std::string error;
    const SceneLens::LensChoice choice;
    ASSERT_TRUE(SceneLens::resolve(stage, kCamB, choice, PXR_NS::UsdTimeCode(1.), &first, &warning, &error)) << error;
    ASSERT_TRUE(SceneLens::resolve(stage, kCamB, choice, PXR_NS::UsdTimeCode(11.), &last, &warning, &error)) << error;
    EXPECT_TRUE(first.active);
    EXPECT_TRUE(last.active);
    EXPECT_EQ(LensModels::eModelNuke, first.model);
    EXPECT_NEAR(0.125, first.params[LensModelParams::eParamK1][0], 1e-6);
    EXPECT_NEAR(0.25, last.params[LensModelParams::eParamK1][0], 1e-6);
    EXPECT_NEAR(-0.0625, first.params[LensModelParams::eParamK2][0], 1e-6);
    EXPECT_NEAR(-0.0625, last.params[LensModelParams::eParamK2][0], 1e-6);
}

TEST_F(USDLensDistortionTest, LensNameNamesTheLensPrim)
{
    NodePtr reader = createReader();
    ASSERT_TRUE(bool(reader));
    NodePtr node = createLens(reader, "/World/CamB", "append", 0.125);
    ASSERT_TRUE(bool(node));
    KnobStringPtr name = getKnob<KnobString>(node, kUSDLensDistortionParamLensName);
    ASSERT_TRUE(bool(name));
    EXPECT_EQ(std::string("lens"), name->getValue());
    name->setValue("renamed");

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(SceneLens::isLens(stage->GetPrimAtPath(kCamB.AppendChild(PXR_NS::TfToken("renamed")))));
    EXPECT_FALSE(SceneLens::isLens(stage->GetPrimAtPath(kCamB.AppendChild(PXR_NS::TfToken("lens")))));
}

TEST_F(USDLensDistortionTest, TheLensModelShowsOnlyItsKnobs)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLENSDISTORTION));
    ASSERT_TRUE(bool(node));
    KnobChoicePtr model = getKnob<KnobChoice>(node, "model");
    ASSERT_TRUE(bool(model));
    KnobDoublePtr k1 = getKnob<KnobDouble>(node, kLensDistortionParamK1);
    KnobDoublePtr classic = getKnob<KnobDouble>(node, kLensDistortionParam3DEDistortion);
    KnobDoublePtr panoA = getKnob<KnobDouble>(node, kLensDistortionParamPanoToolsA);
    ASSERT_TRUE(k1 && classic && panoA);

    EXPECT_EQ((int)LensModels::eModelNuke, model->getValue());
    EXPECT_FALSE(k1->getIsSecret());
    EXPECT_TRUE(k1->isEnabled(0));
    EXPECT_TRUE(classic->getIsSecret());
    EXPECT_FALSE(classic->isEnabled(0));
    EXPECT_TRUE(panoA->getIsSecret());

    model->setValue((int)LensModels::eModel3DEClassic);
    EXPECT_TRUE(k1->getIsSecret());
    EXPECT_FALSE(k1->isEnabled(0));
    EXPECT_FALSE(classic->getIsSecret());
    EXPECT_TRUE(classic->isEnabled(0));
    EXPECT_TRUE(panoA->getIsSecret());

    model->setValue((int)LensModels::eModelPanoTools);
    EXPECT_TRUE(classic->getIsSecret());
    EXPECT_FALSE(panoA->getIsSecret());
    EXPECT_TRUE(panoA->isEnabled(0));

    model->setValue((int)LensModels::eModelNuke);
    EXPECT_FALSE(k1->getIsSecret());
    EXPECT_TRUE(panoA->getIsSecret());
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

namespace {
// The asset path the file at path authors on attribute of camera's lens "lens", as written.
std::string
writtenMapPath(const QString& path,
               const PXR_NS::SdfPath& camera,
               const char* attribute)
{
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
    EXPECT_TRUE(bool(stage));
    const PXR_NS::UsdPrim lens = stage ? stage->GetPrimAtPath(camera.AppendChild(PXR_NS::TfToken("lens"))) : PXR_NS::UsdPrim();
    EXPECT_TRUE(lens.IsValid());
    const PXR_NS::UsdAttribute map = lens ? lens.GetAttribute(PXR_NS::TfToken(attribute)) : PXR_NS::UsdAttribute();
    PXR_NS::SdfAssetPath asset;
    if (!map || !map.Get(&asset)) {
        return std::string();
    }

    return asset.GetAssetPath();
}
} // anonymous namespace

// A USDLensDistortion with Model None, its maps on the inputs or in files, written by USDWrite.
class USDLensDistortionMapTest
    : public USDLensDistortionTest {
protected:
    NodePtr createMapLens(const NodePtr& reader)
    {
        NodePtr node = createLens(reader, "/World/CamB", "append", 0.);
        if (!node) {
            return node;
        }
        KnobChoicePtr model = getKnob<KnobChoice>(node, "model");
        EXPECT_TRUE(bool(model));
        if (model) {
            model->setValueFromID(kSceneLensModelNone, 0);
            EXPECT_EQ(std::string(kSceneLensModelNone), model->getActiveEntry().id);
        }

        return node;
    }

    NodePtr createConstant(const std::string& name,
                           bool animated)
    {
        NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
        EXPECT_TRUE(bool(constant));
        if (!constant) {
            return constant;
        }
        constant->setScriptName(name);
        KnobColorPtr color = getKnob<KnobColor>(constant, kConstantParamColor);
        EXPECT_TRUE(bool(color));
        if (!color) {
            return NodePtr();
        }
        if (animated) {
            for (int frame = 1; frame <= 3; ++frame) {
                color->setValueAtTime(frame, 0.25 * frame, ViewSpec::all(), 0);
            }
        } else {
            color->setValue(0.5, ViewSpec::all(), 0);
        }
        color->setValue(0.25, ViewSpec::all(), 1);
        color->setValue(1., ViewSpec::all(), 3);

        return constant;
    }

    NodePtr createWriter(const NodePtr& input,
                         const QString& path)
    {
        NodePtr writer = createNode(QString::fromUtf8(PLUGINID_NATRON_USDWRITE));
        EXPECT_TRUE(bool(writer));
        if (!writer) {
            return writer;
        }
        EXPECT_TRUE(writer->connectInput(input, 0));
        KnobOutputFilePtr file = getKnob<KnobOutputFile>(writer, kUSDWriteParamFile);
        KnobChoicePtr exportMode = getKnob<KnobChoice>(writer, kUSDWriteParamExportMode);
        KnobChoicePtr pathMode = getKnob<KnobChoice>(writer, kUSDWriteParamPathMode);
        KnobChoicePtr frameRange = getKnob<KnobChoice>(writer, kUSDWriteParamFrameRange);
        KnobIntPtr first = getKnob<KnobInt>(writer, kUSDWriteParamFirstFrame);
        KnobIntPtr last = getKnob<KnobInt>(writer, kUSDWriteParamLastFrame);
        KnobBoolPtr exportLive = getKnob<KnobBool>(writer, kUSDWriteParamExportLiveTextures);
        EXPECT_TRUE(file && exportMode && pathMode && frameRange && first && last && exportLive);
        if (!(file && exportMode && pathMode && frameRange && first && last && exportLive)) {
            return NodePtr();
        }
        file->setValue(path.toStdString());
        exportMode->setValue((int)USDWrite::eExportModeFlattened);
        pathMode->setValue((int)USDWrite::ePathModeRelative);
        frameRange->setValue((int)USDWrite::eFrameRangeManual);
        first->setValue(1);
        last->setValue(1);
        exportLive->setValue(true);

        return writer;
    }

    // A write runs on a render thread, and the live textures it exports are not rendered on the main thread.
    static StatusEnum writeOffMainThread(const NodePtr& node)
    {
        USDWrite* writer = dynamic_cast<USDWrite*>(node->getEffectInstance().get());
        EXPECT_TRUE(writer != nullptr);
        if (!writer) {
            return eStatusFailed;
        }
        StatusEnum status = eStatusFailed;
        std::thread renderThread([&]() { status = writer->writeFrameRange(1, 1, ViewIdx(0)); });
        renderThread.join();

        return status;
    }

    static SceneLens::LensSample resolveLens(const PXR_NS::UsdStageRefPtr& stage,
                                             const PXR_NS::SdfPath& camera,
                                             double time)
    {
        SceneLens::LensSample sample;
        std::string warning;
        std::string error;
        EXPECT_TRUE(SceneLens::resolve(stage, camera, choiceOf(SceneLens::LensChoice::eKindNamed, "lens"), PXR_NS::UsdTimeCode(time), &sample, &warning, &error)) << error;

        return sample;
    }
};

TEST_F(USDLensDistortionMapTest, AConnectedSTMapInputAuthorsAResolvableUriThatUsdWriteExports)
{
    NodePtr reader = createReader();
    ASSERT_TRUE(bool(reader));
    NodePtr node = createMapLens(reader);
    ASSERT_TRUE(bool(node));
    NodePtr constant = createConstant("Constant1", false);
    ASSERT_TRUE(bool(constant));
    ASSERT_TRUE(node->connectInput(constant, kUSDLensDistortionInputUndistortMap));
    // The connected input wins over the file of its direction.
    KnobFilePtr undistortFile = getKnob<KnobFile>(node, kUSDLensDistortionParamUndistortMapFile);
    ASSERT_TRUE(bool(undistortFile));
    undistortFile->setValue(_dir.filePath(QString::fromUtf8("ignored.exr")).toStdString());

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const SceneLens::LensSample sample = resolveLens(stage, kCamB, 1.);
    EXPECT_FALSE(sample.active);
    ASSERT_TRUE(sample.hasMap());
    EXPECT_EQ(SceneLens::eMapTypeSTMap, sample.mapType);
    EXPECT_TRUE(sample.redistortMap.empty());
    const std::string uri = sample.undistortMap;
    ASSERT_EQ(0u, uri.rfind(std::string(kLiveTextureScheme) + "://", 0)) << uri;

    const LiveTextureSourceList sources = SceneOps::getLiveTextures(payload);
    bool recorded = false;
    for (const LiveTextureSource& source : sources) {
        recorded = recorded || (source.getUri(1.) == uri);
    }
    EXPECT_TRUE(recorded) << uri;
    int failed = -1;
    std::thread renderThread([&]() { failed = LiveTextureStore::instance().prepare(sources, 1.); });
    renderThread.join();
    EXPECT_EQ(0, failed);
    EXPECT_TRUE(bool(LiveTextureStore::instance().find(uri))) << uri;

    QTemporaryDir out;
    ASSERT_TRUE(out.isValid());
    const QString path = out.filePath(QString::fromUtf8("scene.usda"));
    NodePtr writer = createWriter(node, path);
    ASSERT_TRUE(bool(writer));
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer));
    const QString exported = out.filePath(QString::fromUtf8("scene.usda_textures/Constant1_rgba.exr"));
    EXPECT_TRUE(QFileInfo::exists(exported)) << exported.toStdString();
    EXPECT_EQ(std::string("./scene.usda_textures/Constant1_rgba.exr"), writtenMapPath(path, kCamB, kSceneLensAttrUndistortMap));
}

TEST_F(USDLensDistortionMapTest, AnExportedMapReadsBackAsTheLiveImageItWas)
{
    getApp()->getProject()->setOrAddProjectFormat(Format(0, 0, 64, 48, "lensMapExport64x48", 2.));
    NodePtr reader = createReader();
    ASSERT_TRUE(bool(reader));
    NodePtr node = createMapLens(reader);
    ASSERT_TRUE(bool(node));
    NodePtr constant = createConstant("Constant1", false);
    ASSERT_TRUE(bool(constant));
    // No half float holds it.
    getKnob<KnobColor>(constant, kConstantParamColor)->setValue(0.1, ViewSpec::all(), 0);
    KnobChoicePtr extent = getKnob<KnobChoice>(constant, kNativeGeneratorParamExtent);
    KnobDoublePtr bottomLeft = getKnob<KnobDouble>(constant, kNativeGeneratorParamBottomLeft);
    KnobDoublePtr size = getKnob<KnobDouble>(constant, kNativeGeneratorParamSize);
    ASSERT_TRUE(extent && bottomLeft && size);
    extent->setValueFromID(kNativeGeneratorExtentSize, 0);
    bottomLeft->setValue(-16., ViewSpec::all(), 0);
    bottomLeft->setValue(-6., ViewSpec::all(), 1);
    size->setValue(100., ViewSpec::all(), 0);
    size->setValue(70., ViewSpec::all(), 1);
    ASSERT_TRUE(node->connectInput(constant, kUSDLensDistortionInputUndistortMap));

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const SceneLensMaps::Request live = SceneLensMaps::makeRequest(resolveLens(stage, kCamB, 1.), 1., SceneOps::getLiveTextures(payload));

    QTemporaryDir out;
    ASSERT_TRUE(out.isValid());
    NodePtr writer = createWriter(node, out.filePath(QString::fromUtf8("scene.usda")));
    ASSERT_TRUE(bool(writer));
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer));
    SceneLensMaps::Request exported;
    exported.undistortMap = out.filePath(QString::fromUtf8("scene.usda_textures/Constant1_rgba.exr")).toStdString();

    SceneLensMaps::MapConstPtr before, after;
    std::string error;
    SceneLensMaps::Status status = SceneLensMaps::eStatusFailed;
    std::thread loader([&]() {
        status = SceneLensMaps::load(live, SceneLensMaps::eDirectionUndistort, std::function<bool()>(), &before, &error);
        if (status == SceneLensMaps::eStatusLoaded) {
            status = SceneLensMaps::load(exported, SceneLensMaps::eDirectionUndistort, std::function<bool()>(), &after, &error);
        }
    });
    loader.join();
    ASSERT_EQ(SceneLensMaps::eStatusLoaded, status) << error;
    ASSERT_FALSE(before->window.window == before->window.format);
    EXPECT_TRUE(before->window.format == after->window.format);
    EXPECT_TRUE(before->window.window == after->window.window);
    EXPECT_EQ(before->window.pixelAspectRatio, after->window.pixelAspectRatio);
    ASSERT_EQ(before->buffer->getWidth(), after->buffer->getWidth());
    ASSERT_EQ(before->buffer->getHeight(), after->buffer->getHeight());
    int mismatches = 0;
    int positions = 0;
    for (int j = 0; j < before->buffer->getHeight(); ++j) {
        const float* a = before->buffer->getRow(j);
        const float* b = after->buffer->getRow(j);
        for (int i = 0; i < 4 * before->buffer->getWidth(); ++i) {
            mismatches += (a[i] != b[i]) ? 1 : 0;
            positions += ((i % 4 == 0) && (a[i] == 0.1f)) ? 1 : 0;
        }
    }
    EXPECT_EQ(0, mismatches);
    EXPECT_GT(positions, 0);
}

TEST_F(USDLensDistortionMapTest, AnAnimatedInputAuthorsAMapPerFrameAndAStillOneOnce)
{
    NodePtr reader = createReader();
    ASSERT_TRUE(bool(reader));
    NodePtr node = createMapLens(reader);
    ASSERT_TRUE(bool(node));
    NodePtr animated = createConstant("Constant1", true);
    ASSERT_TRUE(bool(animated));
    ASSERT_TRUE(node->connectInput(animated, kUSDLensDistortionInputRedistortMap));

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    const PXR_NS::SdfLayerRefPtr layer = payload.getImpl() ? payload.getImpl()->top.layer : PXR_NS::SdfLayerRefPtr();
    ASSERT_TRUE(bool(layer));
    const PXR_NS::SdfPath lensPath = kCamB.AppendChild(PXR_NS::TfToken("lens"));
    const PXR_NS::SdfPath redistort = lensPath.AppendProperty(PXR_NS::TfToken(kSceneLensAttrRedistortMap));
    EXPECT_GE(layer->GetNumTimeSamplesForPath(redistort), (std::size_t)1);
    EXPECT_FALSE(layer->HasField(lensPath.AppendProperty(PXR_NS::TfToken(kSceneLensAttrUndistortMap)), PXR_NS::SdfFieldKeys->Default));

    ASSERT_EQ(kUSDLensDistortionInputRedistortMap, node->disconnectInput(kUSDLensDistortionInputRedistortMap));
    NodePtr still = createConstant("Constant2", false);
    ASSERT_TRUE(bool(still));
    ASSERT_TRUE(node->connectInput(still, kUSDLensDistortionInputRedistortMap));
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    const PXR_NS::SdfLayerRefPtr stillLayer = payload.getImpl() ? payload.getImpl()->top.layer : PXR_NS::SdfLayerRefPtr();
    ASSERT_TRUE(bool(stillLayer));
    EXPECT_EQ((std::size_t)0, stillLayer->GetNumTimeSamplesForPath(redistort));
    EXPECT_TRUE(stillLayer->HasField(redistort, PXR_NS::SdfFieldKeys->Default));
}

TEST_F(USDLensDistortionMapTest, AFileMapRoundTripsThroughUsdWriteAndUsdReadWithARewrittenPath)
{
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    ASSERT_TRUE(QDir(root.path()).mkpath(QString::fromUtf8("maps")));
    const QString mapPath = root.filePath(QString::fromUtf8("maps/undistort.exr"));
    {
        QFile f(mapPath);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write("map");
    }

    NodePtr reader = createReader();
    ASSERT_TRUE(bool(reader));
    NodePtr node = createMapLens(reader);
    ASSERT_TRUE(bool(node));
    KnobFilePtr undistortFile = getKnob<KnobFile>(node, kUSDLensDistortionParamUndistortMapFile);
    KnobChoicePtr mapType = getKnob<KnobChoice>(node, kUSDLensDistortionParamMapType);
    KnobDoublePtr scale = getKnob<KnobDouble>(node, kUSDLensDistortionParamIDistortScale);
    ASSERT_TRUE(bool(undistortFile));
    ASSERT_TRUE(bool(mapType));
    ASSERT_TRUE(bool(scale));
    undistortFile->setValue(mapPath.toStdString());
    mapType->setValueFromID(kSceneLensMapTypeIDistort, 0);
    EXPECT_EQ(std::string(kSceneLensMapTypeIDistort), mapType->getActiveEntry().id);
    scale->setValue(2.);

    ASSERT_TRUE(QDir(root.path()).mkpath(QString::fromUtf8("out")));
    const QString path = root.filePath(QString::fromUtf8("out/scene.usda"));
    NodePtr writer = createWriter(node, path);
    ASSERT_TRUE(bool(writer));
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer));
    EXPECT_EQ(std::string("../maps/undistort.exr"), writtenMapPath(path, kCamB, kSceneLensAttrUndistortMap));

    NodePtr readBack = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
    ASSERT_TRUE(bool(readBack));
    KnobFilePtr readFile = getKnob<KnobFile>(readBack, kUSDReadParamFile);
    ASSERT_TRUE(bool(readFile));
    readFile->setValue(path.toStdString());
    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(readBack, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const SceneLens::LensSample sample = resolveLens(stage, kCamB, 1.);
    EXPECT_FALSE(sample.active);
    ASSERT_TRUE(sample.hasMap());
    EXPECT_EQ(SceneLens::eMapTypeIDistort, sample.mapType);
    EXPECT_DOUBLE_EQ(2., sample.idistortScale);
    EXPECT_TRUE(sample.redistortMap.empty());
    EXPECT_EQ(QFileInfo(mapPath).canonicalFilePath().toStdString(), QFileInfo(QString::fromStdString(sample.undistortMap)).canonicalFilePath().toStdString());
}

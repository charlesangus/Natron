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
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneLens.h"
#include "Engine/Nodes/Scene/SceneLensSource.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneSchemas.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDCard.h"
#include "Engine/Nodes/Scene/USDProjectUV.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Transform/LensModelParams.h"
#include "Engine/Nodes/Transform/LensModels.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
template <typename K>
K*
getKnob(const NodePtr& node,
        const char* name)
{
    return dynamic_cast<K*>(node->getKnobByName(name).get());
}

PXR_NS::SdfPath
getNodePath(const NodePtr& node)
{
    return PXR_NS::SdfPath("/" + node->getScriptName_mt_safe());
}

// The st of the mesh at path, one value per face vertex, or empty when it has none.
PXR_NS::VtVec2fArray
getFlattenedSt(const PXR_NS::UsdStageRefPtr& stage,
               const PXR_NS::SdfPath& path,
               PXR_NS::UsdTimeCode time = PXR_NS::UsdTimeCode::Default())
{
    PXR_NS::VtVec2fArray values;
    const PXR_NS::UsdGeomPrimvar primvar = PXR_NS::UsdGeomPrimvarsAPI(stage->GetPrimAtPath(path)).GetPrimvar(PXR_NS::TfToken("st"));

    EXPECT_TRUE(bool(primvar)) << path.GetString();
    if (primvar) {
        EXPECT_EQ(PXR_NS::UsdGeomTokens->faceVarying, primvar.GetInterpolation());
        EXPECT_TRUE(primvar.ComputeFlattened(&values, time));
    }

    return values;
}

void
expectSameUVs(const PXR_NS::VtVec2fArray& expected,
              const PXR_NS::VtVec2fArray& actual,
              float tolerance)
{
    ASSERT_EQ(expected.size(), actual.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        EXPECT_NEAR(expected[i][0], actual[i][0], tolerance) << "face vertex " << i;
        EXPECT_NEAR(expected[i][1], actual[i][1], tolerance) << "face vertex " << i;
    }
}

const PXR_NS::SdfPath kLensCamera("/World/Cam");
const PXR_NS::SdfPath kGrid("/World/Grid");

/**
 * @brief A 2 by 1 grid of 4 x 2 quads at the origin facing +Z, and a camera on +Z whose 2:1
 * aperture frames it exactly, as createRig() places them.
 **/
PXR_NS::UsdStageRefPtr
openGridStage()
{
    if (!SceneSchemas::registerLensSchema(nullptr)) {
        return PXR_NS::UsdStageRefPtr();
    }
    const int columns = 4;
    const int rows = 2;
    std::string points;
    for (int j = 0; j <= rows; ++j) {
        for (int i = 0; i <= columns; ++i) {
            points += (points.empty() ? "(" : ", (") + std::to_string(-1. + 2. * i / columns) + ", " + std::to_string(-0.5 + 1. * j / rows) + ", 0)";
        }
    }
    std::string counts;
    std::string indices;
    for (int j = 0; j < rows; ++j) {
        for (int i = 0; i < columns; ++i) {
            const int a = j * (columns + 1) + i;
            counts += counts.empty() ? "4" : ", 4";
            indices += (indices.empty() ? "" : ", ") + std::to_string(a) + ", " + std::to_string(a + 1) + ", " + std::to_string(a + columns + 2) + ", "
                + std::to_string(a + columns + 1);
        }
    }
    const std::string text = "#usda 1.0\n"
                             "def Xform \"World\"\n{\n"
                             "    def Camera \"Cam\"\n    {\n"
                             "        float focalLength = 50\n"
                             "        float horizontalAperture = 36\n"
                             "        float verticalAperture = 18\n"
                             "        double3 xformOp:translate = (0, 0, 2.7777777777777777)\n"
                             "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                             "    }\n"
                             "    def Mesh \"Grid\"\n    {\n"
                             "        point3f[] points = ["
        + points + "]\n"
                   "        int[] faceVertexCounts = ["
        + counts + "]\n"
                   "        int[] faceVertexIndices = ["
        + indices + "]\n"
                    "    }\n}\n";
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    if (!layer->ImportFromString(text)) {
        return PXR_NS::UsdStageRefPtr();
    }

    return PXR_NS::UsdStage::Open(layer);
}

// A Radial lens with only K1 set.
SceneLens::LensValues
barrelLens()
{
    SceneLens::LensValues values;
    values.model = LensModels::eModelNuke;
    values.params[LensModelParams::eParamK1].values = { { -0.1, 0. } };

    return values;
}
} // anonymous namespace

class USDProjectUVTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    // A 2:1 card at the origin facing +Z, the camera on +Z framing it exactly, and the
    // projection between them with the camera on its Camera input.
    void createRig()
    {
        ProjectPtr project = getApp()->getProject();
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, 2000, 1000, "wide2to1", 1.));

        card = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCARD));
        ASSERT_TRUE(bool(card));
        ASSERT_DOUBLE_EQ(2., getKnob<KnobDouble>(card, kSceneParamScale)->getValue(0));

        camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
        ASSERT_TRUE(bool(camera));
        getKnob<KnobDouble>(camera, kUSDCameraParamFocalLength)->setValue(50.);
        getKnob<KnobDouble>(camera, kUSDCameraParamHorizontalAperture)->setValue(36.);
        getKnob<KnobDouble>(camera, kUSDCameraParamVerticalAperture)->setValue(18.);
        // Half the aperture over the focal length is the half-width per unit of distance: 18/50
        // spans the card's half-width of 1 at 50/18.
        getKnob<KnobDouble>(camera, kSceneParamTranslate)->setValue(kDistance, ViewSpec::all(), 2);

        projector = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPROJECTUV));
        ASSERT_TRUE(bool(projector));
        ASSERT_TRUE(projector->connectInput(card, 0));
        ASSERT_TRUE(projector->connectInput(camera, 1));
        getKnob<KnobString>(projector, kUSDProjectUVParamPrimPattern)->setValue(getNodePath(card).GetString());
    }

    static EffectInstance::RenderRoIRetCode evaluate(const NodePtr& node,
                                                     ScenePayload* payload,
                                                     std::string* error)
    {
        return node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), payload, error);
    }

    static PXR_NS::UsdStageRefPtr composeNode(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload, &error)) << error;

        return SceneOps::compose(payload);
    }

    static QString getMessage(const NodePtr& node)
    {
        QString message;
        int type = 0;

        node->getPersistentMessage(&message, &type, false);

        return message;
    }

    // A USDRead of stage, saved in the test's directory, feeding the projection on its own.
    void createReaderRig(const PXR_NS::UsdStageRefPtr& stage)
    {
        ASSERT_TRUE(dir.isValid());
        ProjectPtr project = getApp()->getProject();
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, 2000, 1000, "wide2to1", 1.));
        const std::string path = (dir.path() + QString::fromUtf8("/grid.usda")).toStdString();
        ASSERT_TRUE(stage->GetRootLayer()->Export(path));

        reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        ASSERT_TRUE(bool(reader));
        KnobFile* file = getKnob<KnobFile>(reader, kUSDReadParamFile);
        ASSERT_TRUE(file != nullptr);
        file->setValue(path);

        projector = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPROJECTUV));
        ASSERT_TRUE(bool(projector));
        ASSERT_TRUE(projector->connectInput(reader, 0));
        getKnob<KnobString>(projector, kUSDProjectUVParamPrimPattern)->setValue(kGrid.GetString());
        getKnob<KnobString>(projector, kUSDProjectUVParamCameraPath)->setValue(kLensCamera.GetString());
    }

    void setLens(const std::string& id)
    {
        KnobChoice* lens = getKnob<KnobChoice>(projector, kUSDProjectUVParamLens);
        ASSERT_TRUE(lens != nullptr);
        lens->setValueFromID(id, 0);
        ASSERT_EQ(id, lens->getActiveEntry().id);
    }

    static constexpr double kDistance = 50. / 18.;

    QTemporaryDir dir;
    NodePtr reader;

    NodePtr card;
    NodePtr camera;
    NodePtr projector;
};

TEST_F(USDProjectUVTest, ACameraFacingCardFillingTheFrameGetsUVsFromCornerToCorner)
{
    createRig();
    ASSERT_TRUE(bool(projector));
    const PXR_NS::VtVec2fArray cardSt = getFlattenedSt(composeNode(card), getNodePath(card));
    ASSERT_FALSE(cardSt.empty());

    PXR_NS::UsdStageRefPtr stage = composeNode(projector);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::VtVec2fArray projected = getFlattenedSt(stage, getNodePath(card));
    // The card's own st runs (0, 0) at its bottom left to (1, 1) at its top right, as the frame does.
    expectSameUVs(cardSt, projected, 1e-4f);
    float minU = 1e9f, minV = 1e9f, maxU = -1e9f, maxV = -1e9f;
    for (const PXR_NS::GfVec2f& uv : projected) {
        minU = std::min(minU, uv[0]);
        minV = std::min(minV, uv[1]);
        maxU = std::max(maxU, uv[0]);
        maxV = std::max(maxV, uv[1]);
    }
    EXPECT_NEAR(0.f, minU, 1e-4f);
    EXPECT_NEAR(0.f, minV, 1e-4f);
    EXPECT_NEAR(1.f, maxU, 1e-4f);
    EXPECT_NEAR(1.f, maxV, 1e-4f);
    // Nothing moves, so the UVs are a default value.
    const PXR_NS::UsdGeomPrimvar primvar = PXR_NS::UsdGeomPrimvarsAPI(stage->GetPrimAtPath(getNodePath(card))).GetPrimvar(PXR_NS::TfToken("st"));
    EXPECT_EQ((std::size_t)0, primvar.GetAttr().GetNumTimeSamples());
    EXPECT_FALSE(projector->hasPersistentMessage()) << getMessage(projector).toStdString();
}

TEST_F(USDProjectUVTest, MovingTheCameraMovesTheUVs)
{
    createRig();
    ASSERT_TRUE(bool(projector));
    const PXR_NS::VtVec2fArray cardSt = getFlattenedSt(composeNode(card), getNodePath(card));
    // Half a unit right is a quarter of the frame's width of 2.
    getKnob<KnobDouble>(camera, kSceneParamTranslate)->setValue(0.5, ViewSpec::all(), 0);

    const PXR_NS::VtVec2fArray projected = getFlattenedSt(composeNode(projector), getNodePath(card));
    ASSERT_EQ(cardSt.size(), projected.size());
    for (std::size_t i = 0; i < cardSt.size(); ++i) {
        EXPECT_NEAR(cardSt[i][0] - 0.25f, projected[i][0], 1e-4f) << "face vertex " << i;
        EXPECT_NEAR(cardSt[i][1], projected[i][1], 1e-4f) << "face vertex " << i;
    }
}

TEST_F(USDProjectUVTest, AnAnimatedCameraAuthorsASampleAtEveryProjectFrame)
{
    createRig();
    ASSERT_TRUE(bool(projector));
    double first = 0., last = 0.;
    getApp()->getFrameRange(&first, &last);
    ASSERT_LE(first, 1.);
    ASSERT_GE(last, 11.);
    KnobDouble* translate = getKnob<KnobDouble>(camera, kSceneParamTranslate);
    translate->setValueAtTime(1., 0., ViewSpec::all(), 0);
    translate->setValueAtTime(11., 0.5, ViewSpec::all(), 0);

    PXR_NS::UsdStageRefPtr stage = composeNode(projector);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomPrimvar primvar = PXR_NS::UsdGeomPrimvarsAPI(stage->GetPrimAtPath(getNodePath(card))).GetPrimvar(PXR_NS::TfToken("st"));
    ASSERT_TRUE(bool(primvar));
    EXPECT_EQ((std::size_t)(std::floor(last) - std::ceil(first) + 1.), primvar.GetAttr().GetNumTimeSamples());
    const PXR_NS::VtVec2fArray atFirst = getFlattenedSt(stage, getNodePath(card), PXR_NS::UsdTimeCode(1.));
    const PXR_NS::VtVec2fArray atLast = getFlattenedSt(stage, getNodePath(card), PXR_NS::UsdTimeCode(11.));
    ASSERT_EQ(atFirst.size(), atLast.size());
    ASSERT_FALSE(atFirst.empty());
    EXPECT_NEAR(atFirst[0][0] - 0.25f, atLast[0][0], 1e-4f);

    // Held, the camera stays where it is at the hold frame on every frame.
    getKnob<KnobBool>(projector, kUSDProjectUVParamUseFrameHold)->setValue(true);
    getKnob<KnobDouble>(projector, kUSDProjectUVParamFrameHold)->setValue(11.);
    stage = composeNode(projector);
    ASSERT_TRUE(bool(stage));
    expectSameUVs(atLast, getFlattenedSt(stage, getNodePath(card), PXR_NS::UsdTimeCode(1.)), 1e-4f);
}

TEST_F(USDProjectUVTest, BackOnlyKeepsTheStOfFacesFacingTheCamera)
{
    createRig();
    ASSERT_TRUE(bool(projector));
    const PXR_NS::VtVec2fArray cardSt = getFlattenedSt(composeNode(card), getNodePath(card));
    getKnob<KnobBool>(projector, kUSDProjectUVParamInvertU)->setValue(true);

    PXR_NS::VtVec2fArray projected = getFlattenedSt(composeNode(projector), getNodePath(card));
    ASSERT_EQ(cardSt.size(), projected.size());
    ASSERT_FALSE(cardSt.empty());
    EXPECT_NEAR(1.f - cardSt[0][0], projected[0][0], 1e-4f);

    getKnob<KnobChoice>(projector, kUSDProjectUVParamProjectOn)->setValue((int)USDProjectUV::eProjectOnBack);
    projected = getFlattenedSt(composeNode(projector), getNodePath(card));
    expectSameUVs(cardSt, projected, 0.f);
}

// A camera path no camera has yet passes the scene through with a warning until a camera at that path
// arrives.
TEST_F(USDProjectUVTest, ACameraPathTheSceneLacksYetPassesTheSceneThroughUntilTheCameraArrives)
{
    createRig();
    ASSERT_TRUE(bool(projector));
    // Half a unit right, the camera moves the card's projected UVs a quarter of the frame left of its own.
    getKnob<KnobDouble>(camera, kSceneParamTranslate)->setValue(0.5, ViewSpec::all(), 0);
    const PXR_NS::VtVec2fArray cardSt = getFlattenedSt(composeNode(card), getNodePath(card));
    const PXR_NS::VtVec2fArray projectedSt = getFlattenedSt(composeNode(projector), getNodePath(card));
    ASSERT_EQ(cardSt.size(), projectedSt.size());
    ASSERT_FALSE(cardSt.empty());
    EXPECT_NEAR(cardSt[0][0] - 0.25f, projectedSt[0][0], 1e-4f);
    getKnob<KnobString>(projector, kUSDProjectUVParamCameraPath)->setValue("/Later");

    expectSameUVs(cardSt, getFlattenedSt(composeNode(projector), getNodePath(card)), 0.f);
    QString message;
    int type = -1;
    projector->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("/Later"))) << message.toStdString();

    getKnob<KnobString>(camera, kSceneParamPrimPath)->setValue("/Later");
    expectSameUVs(projectedSt, getFlattenedSt(composeNode(projector), getNodePath(card)), 1e-5f);
    EXPECT_FALSE(projector->hasPersistentMessage()) << getMessage(projector).toStdString();
}

TEST_F(USDProjectUVTest, ACameraPathThatIsNoPrimPathIsANodeError)
{
    createRig();
    ASSERT_TRUE(bool(projector));
    getKnob<KnobString>(projector, kUSDProjectUVParamCameraPath)->setValue("not a path");

    ScenePayload payload;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, evaluate(projector, &payload, &error));
    ASSERT_TRUE(projector->hasPersistentMessage());
    EXPECT_TRUE(getMessage(projector).contains(QString::fromUtf8("not a path"))) << getMessage(projector).toStdString();
}

TEST_F(USDProjectUVTest, ThePatternMatchingNothingPassesTheSceneThroughWithAWarning)
{
    createRig();
    ASSERT_TRUE(bool(projector));
    getKnob<KnobString>(projector, kUSDProjectUVParamPrimPattern)->setValue("/Nothing");

    PXR_NS::UsdStageRefPtr stage = composeNode(projector);
    ASSERT_TRUE(bool(stage));
    expectSameUVs(getFlattenedSt(composeNode(card), getNodePath(card)), getFlattenedSt(stage, getNodePath(card)), 0.f);
    ASSERT_TRUE(projector->hasPersistentMessage());
    EXPECT_TRUE(getMessage(projector).contains(QString::fromUtf8("/Nothing"))) << getMessage(projector).toStdString();
}

TEST_F(USDProjectUVTest, TheCameraMenuListsTheCameraInputsCameras)
{
    createRig();
    ASSERT_TRUE(bool(projector));
    USDProjectUV* effect = dynamic_cast<USDProjectUV*>(projector->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    {
        const std::shared_ptr<SceneMenuJob> job = effect->refreshCameraMenu();
        job->wait();
        EXPECT_TRUE(effect->applyCameraMenu(job));
    }
    KnobChoice* menu = getKnob<KnobChoice>(projector, kUSDProjectUVParamCamera);
    KnobString* path = getKnob<KnobString>(projector, kUSDProjectUVParamCameraPath);
    ASSERT_TRUE(menu && path);
    std::vector<ChoiceOption> entries = menu->getEntries_mt_safe();
    ASSERT_EQ((std::size_t)1, entries.size());
    EXPECT_EQ(getNodePath(camera).GetString(), entries[0].id);

    // A path none of them has is listed after them; picking a camera sets the path.
    path->setValue("/Later");
    {
        const std::shared_ptr<SceneMenuJob> job = effect->refreshCameraMenu();
        job->wait();
        EXPECT_TRUE(effect->applyCameraMenu(job));
    }
    entries = menu->getEntries_mt_safe();
    ASSERT_EQ((std::size_t)2, entries.size());
    EXPECT_EQ(std::string("/Later"), entries[1].id);
    EXPECT_EQ(1, menu->getValue());
    menu->onValueChanged(0, ViewSpec::all(), 0, eValueChangedReasonUserEdited, NULL);
    EXPECT_EQ(getNodePath(camera).GetString(), path->getValue());
}

TEST_F(USDProjectUVTest, TheLensMenuIsLabelledAndStartsWithDefaultAndNone)
{
    createRig();
    ASSERT_TRUE(bool(projector));
    KnobChoice* lens = getKnob<KnobChoice>(projector, kUSDProjectUVParamLens);
    ASSERT_TRUE(lens != nullptr);
    EXPECT_EQ(std::string("Lens"), lens->getLabel());
    const std::vector<ChoiceOption> entries = lens->getEntries_mt_safe();
    ASSERT_LE((std::size_t)2, entries.size());
    EXPECT_EQ(SceneLensSource::defaultLensId(), entries[0].id);
    EXPECT_EQ(SceneLensSource::noneLensId(), entries[1].id);
    EXPECT_EQ(SceneLensSource::defaultLensId(), lens->getActiveEntry().id);
}

// A camera without a lens projects as it always has, under Default and None alike.
TEST_F(USDProjectUVTest, ACameraWithoutALensOrLensNoneKeepsTheUndistortedUVs)
{
    createRig();
    ASSERT_TRUE(bool(projector));
    const PXR_NS::VtVec2fArray cardSt = getFlattenedSt(composeNode(card), getNodePath(card));
    ASSERT_FALSE(cardSt.empty());

    expectSameUVs(cardSt, getFlattenedSt(composeNode(projector), getNodePath(card)), 1e-4f);
    EXPECT_FALSE(projector->hasPersistentMessage()) << getMessage(projector).toStdString();

    setLens(SceneLensSource::noneLensId());
    expectSameUVs(cardSt, getFlattenedSt(composeNode(projector), getNodePath(card)), 1e-4f);
    EXPECT_FALSE(projector->hasPersistentMessage()) << getMessage(projector).toStdString();
}

TEST_F(USDProjectUVTest, ABarrelLensMovesEveryGridVertexUVByTheModelsForwardMap)
{
    const PXR_NS::UsdStageRefPtr stage = openGridStage();
    ASSERT_TRUE(stage != nullptr);
    std::string error;
    ASSERT_TRUE(SceneLens::authorLens(stage, kLensCamera, "barrel", barrelLens(), SceneLens::eAddModeAppend, &error)) << error;
    createReaderRig(stage);
    ASSERT_TRUE(bool(projector));

    // The aperture has the format's aspect, so Fit Mode spreads the lens over exactly the format.
    SceneLens::LensSample sample;
    std::string warning;
    ASSERT_TRUE(SceneLens::resolve(stage, kLensCamera, SceneLens::choiceFromId(SceneLensSource::defaultLensId()), PXR_NS::UsdTimeCode::Default(),
                                   &sample, &warning, &error))
        << error;
    ASSERT_TRUE(sample.active);
    const LensModels::Frame format = { 0., 0., 2000., 1000., 1. };
    LensModels::Model model;
    ASSERT_TRUE(SceneLens::buildModel(sample, PXR_NS::UsdGeomCamera(stage->GetPrimAtPath(kLensCamera)), PXR_NS::UsdTimeCode::Default(), format, &model, &error))
        << error;

    setLens(SceneLensSource::noneLensId());
    const PXR_NS::VtVec2fArray undistorted = getFlattenedSt(composeNode(projector), kGrid);
    ASSERT_EQ((std::size_t)32, undistorted.size());
    // Lens None gives the camera's own framing: the grid spans the frame corner to corner.
    for (const PXR_NS::GfVec2f& uv : undistorted) {
        EXPECT_GE(uv[0], -1e-4f);
        EXPECT_LE(uv[0], 1.f + 1e-4f);
        EXPECT_GE(uv[1], -1e-4f);
        EXPECT_LE(uv[1], 1.f + 1e-4f);
    }
    EXPECT_FALSE(projector->hasPersistentMessage()) << getMessage(projector).toStdString();

    setLens(SceneLensSource::defaultLensId());
    const PXR_NS::VtVec2fArray distorted = getFlattenedSt(composeNode(projector), kGrid);
    ASSERT_EQ(undistorted.size(), distorted.size());
    double largest = 0.;
    for (std::size_t i = 0; i < undistorted.size(); ++i) {
        LensModels::Sample expected;
        ASSERT_TRUE(model.map(LensModels::eDirectionDistort, (double)undistorted[i][0] * 2000., (double)undistorted[i][1] * 1000., &expected)) << "face vertex " << i;
        EXPECT_NEAR(expected.x / 2000., (double)distorted[i][0], 1e-6) << "face vertex " << i;
        EXPECT_NEAR(expected.y / 1000., (double)distorted[i][1], 1e-6) << "face vertex " << i;
        largest = std::max(largest, std::abs((double)distorted[i][0] - (double)undistorted[i][0]) + std::abs((double)distorted[i][1] - (double)undistorted[i][1]));
    }
    // The corners move; a lens that changed nothing would pass the comparison above too.
    EXPECT_GT(largest, 1e-3);
    EXPECT_FALSE(projector->hasPersistentMessage()) << getMessage(projector).toStdString();
}

// The camera holds still; only its lens animates, and every frame's UVs follow that frame's lens.
TEST_F(USDProjectUVTest, AnAnimatedLensAuthorsEachFramesDistortion)
{
    double first = 0., last = 0.;
    getApp()->getFrameRange(&first, &last);
    ASSERT_LE(first, 1.);
    ASSERT_GE(last, 11.);
    const PXR_NS::UsdStageRefPtr stage = openGridStage();
    ASSERT_TRUE(stage != nullptr);
    SceneLens::LensValues values = barrelLens();
    values.params[LensModelParams::eParamK1].times = { 1., 11. };
    values.params[LensModelParams::eParamK1].values = { { 0., 0. }, { -0.1, 0. } };
    std::string error;
    ASSERT_TRUE(SceneLens::authorLens(stage, kLensCamera, "barrel", values, SceneLens::eAddModeAppend, &error)) << error;
    createReaderRig(stage);
    ASSERT_TRUE(bool(projector));

    SceneLens::LensSample sample;
    std::string warning;
    ASSERT_TRUE(SceneLens::resolve(stage, kLensCamera, SceneLens::choiceFromId(SceneLensSource::defaultLensId()), PXR_NS::UsdTimeCode(11.),
                                   &sample, &warning, &error))
        << error;
    ASSERT_TRUE(sample.active);
    const LensModels::Frame format = { 0., 0., 2000., 1000., 1. };
    LensModels::Model atLastModel;
    ASSERT_TRUE(SceneLens::buildModel(sample, PXR_NS::UsdGeomCamera(stage->GetPrimAtPath(kLensCamera)), PXR_NS::UsdTimeCode(11.), format, &atLastModel, &error))
        << error;

    setLens(SceneLensSource::noneLensId());
    const PXR_NS::VtVec2fArray undistorted = getFlattenedSt(composeNode(projector), kGrid);
    ASSERT_EQ((std::size_t)32, undistorted.size());

    setLens(SceneLensSource::defaultLensId());
    PXR_NS::UsdStageRefPtr projected = composeNode(projector);
    ASSERT_TRUE(bool(projected));
    const PXR_NS::UsdGeomPrimvar primvar = PXR_NS::UsdGeomPrimvarsAPI(projected->GetPrimAtPath(kGrid)).GetPrimvar(PXR_NS::TfToken("st"));
    ASSERT_TRUE(static_cast<bool>(primvar));
    EXPECT_EQ((std::size_t)(std::floor(last) - std::ceil(first) + 1.), primvar.GetAttr().GetNumTimeSamples());

    // K1 is 0 at frame 1: no distortion there.
    expectSameUVs(undistorted, getFlattenedSt(projected, kGrid, PXR_NS::UsdTimeCode(1.)), 1e-5f);
    const PXR_NS::VtVec2fArray atLast = getFlattenedSt(projected, kGrid, PXR_NS::UsdTimeCode(11.));
    ASSERT_EQ(undistorted.size(), atLast.size());
    double largest = 0.;
    for (std::size_t i = 0; i < undistorted.size(); ++i) {
        LensModels::Sample expected;
        ASSERT_TRUE(atLastModel.map(LensModels::eDirectionDistort, (double)undistorted[i][0] * 2000., (double)undistorted[i][1] * 1000., &expected)) << "face vertex " << i;
        EXPECT_NEAR(expected.x / 2000., (double)atLast[i][0], 1e-6) << "face vertex " << i;
        EXPECT_NEAR(expected.y / 1000., (double)atLast[i][1], 1e-6) << "face vertex " << i;
        largest = std::max(largest, std::abs((double)atLast[i][0] - (double)undistorted[i][0]) + std::abs((double)atLast[i][1] - (double)undistorted[i][1]));
    }
    EXPECT_GT(largest, 1e-3);
    EXPECT_FALSE(projector->hasPersistentMessage()) << getMessage(projector).toStdString();

    // Held, every frame takes the lens at the hold frame.
    getKnob<KnobBool>(projector, kUSDProjectUVParamUseFrameHold)->setValue(true);
    getKnob<KnobDouble>(projector, kUSDProjectUVParamFrameHold)->setValue(11.);
    projected = composeNode(projector);
    ASSERT_TRUE(bool(projected));
    expectSameUVs(atLast, getFlattenedSt(projected, kGrid, PXR_NS::UsdTimeCode(1.)), 1e-5f);
}

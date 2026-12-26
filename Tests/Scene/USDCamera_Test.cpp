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

#include <chrono>
#include <cmath>
#include <filesystem>
#include <string>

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
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneSchemas.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDXformPrim.h"
#include "Engine/Nodes/Transform/LensModelParams.h"
#include "Engine/ScenePayload.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
KnobDouble*
getDoubleKnob(const NodePtr& node,
              const char* name)
{
    return dynamic_cast<KnobDouble*>(node->getKnobByName(name).get());
}

// The prim path a node authors by default: "/" and its script name.
PXR_NS::SdfPath
getNodePath(const NodePtr& node)
{
    return PXR_NS::SdfPath("/" + node->getScriptName_mt_safe());
}

float
getFloat(const PXR_NS::UsdAttribute& attribute,
         PXR_NS::UsdTimeCode time = PXR_NS::UsdTimeCode::Default())
{
    float value = -1.f;

    EXPECT_TRUE(attribute.Get(&value, time)) << attribute.GetPath().GetString();

    return value;
}

// /Track/Cam: an animated camera under a translated, turned and scaled Xform, keyed at frames 1
// and 10 (focal length 0.35 then 0.5); /Witness: a still camera. Meters, Y up, 24 timecodes per
// second, as the project's defaults.
const char* const kTrackedCamera = NATRON_TESTS_FIXTURES_DIR "/scene-camera-tracked.usda";

std::string
readFile(const std::string& path)
{
    QFile f(QString::fromStdString(path));

    EXPECT_TRUE(f.open(QIODevice::ReadOnly)) << path;

    return f.readAll().toStdString();
}

void
writeFile(const std::string& path,
          const std::string& content)
{
    {
        QFile f(QString::fromStdString(path));

        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(content.c_str(), (qint64)content.size());
    }
    // Each write a second later than the last: USD reloads a layer only when its file's
    // modification time moved, and two writes can land in one clock tick.
    static int writes = 0;
    ++writes;
    std::error_code ec;
    std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now() + std::chrono::seconds(writes), ec);
    ASSERT_FALSE(ec) << ec.message();
}

std::string
replaceOnce(std::string text,
            const std::string& from,
            const std::string& to)
{
    const std::size_t at = text.find(from);

    EXPECT_NE(std::string::npos, at) << from;
    if (at != std::string::npos) {
        text.replace(at, from.size(), to);
    }

    return text;
}

void
expectSameMatrix(const PXR_NS::GfMatrix4d& expected,
                 const PXR_NS::GfMatrix4d& actual,
                 const char* what)
{
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            EXPECT_NEAR(expected[row][column], actual[row][column], 1e-9) << what << " [" << row << "][" << column << "]";
        }
    }
}

// The camera at path of the file, read directly.
PXR_NS::UsdGeomCamera
getFileCamera(const PXR_NS::UsdStageRefPtr& stage,
              const char* path)
{
    return PXR_NS::UsdGeomCamera(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));
}
} // anonymous namespace

class USDCameraTest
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

    // The node's composed stage, or null after a failed ASSERT.
    static PXR_NS::UsdStageRefPtr composeNode(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload, &error)) << error;

        return SceneOps::compose(payload);
    }

    // A USDCamera reading its camera from the file at path.
    NodePtr createFileCamera(const std::string& path)
    {
        NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));

        if (!camera) {
            return camera;
        }
        KnobFile* file = dynamic_cast<KnobFile*>(camera->getKnobByName(kUSDCameraParamFile).get());
        KnobBool* readFromFile = dynamic_cast<KnobBool*>(camera->getKnobByName(kUSDCameraParamReadFromFile).get());
        if (!file || !readFromFile) {
            return NodePtr();
        }
        file->setValue(path);
        readFromFile->setValue(true);

        return camera;
    }

    static void setToggle(const NodePtr& node,
                          const char* name,
                          bool value)
    {
        KnobBool* toggle = dynamic_cast<KnobBool*>(node->getKnobByName(name).get());

        ASSERT_TRUE(toggle != NULL) << name;
        toggle->setValue(value);
    }

    static void pressReload(const NodePtr& node)
    {
        KnobButton* reload = dynamic_cast<KnobButton*>(node->getKnobByName(kUSDCameraParamReload).get());

        ASSERT_TRUE(reload != NULL);
        reload->trigger();
    }

    static std::string getErrorMessage(const NodePtr& node)
    {
        QString message;
        int type = 0;

        node->getPersistentMessage(&message, &type, false);
        EXPECT_EQ((int)eMessageTypeError, type);

        return message.toStdString();
    }
};

TEST_F(USDCameraTest, DefaultsAuthorAFiftyMillimetreCameraInTenthsOfASceneUnit)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));
    EXPECT_TRUE(camera->getEffectInstance()->producesSceneData());

    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdGeomCamera usdCamera(stage->GetPrimAtPath(getNodePath(camera)));
    ASSERT_TRUE(bool(usdCamera));
    EXPECT_EQ(PXR_NS::TfToken("Camera"), usdCamera.GetPrim().GetTypeName());

    // The project's default scene is in meters, where USD's camera unit (a tenth of a scene
    // unit) is 100 mm.
    EXPECT_FLOAT_EQ(0.5f, getFloat(usdCamera.GetFocalLengthAttr()));
    EXPECT_FLOAT_EQ(0.36f, getFloat(usdCamera.GetHorizontalApertureAttr()));
    EXPECT_FLOAT_EQ(0.24f, getFloat(usdCamera.GetVerticalApertureAttr()));
    EXPECT_FLOAT_EQ(0.f, getFloat(usdCamera.GetHorizontalApertureOffsetAttr()));
    EXPECT_FLOAT_EQ(0.f, getFloat(usdCamera.GetVerticalApertureOffsetAttr()));
    PXR_NS::GfVec2f clipping;
    ASSERT_TRUE(usdCamera.GetClippingRangeAttr().Get(&clipping));
    EXPECT_FLOAT_EQ(0.1f, clipping[0]);
    EXPECT_FLOAT_EQ(10000.f, clipping[1]);
    PXR_NS::TfToken projection;
    ASSERT_TRUE(usdCamera.GetProjectionAttr().Get(&projection));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->perspective, projection);
    // Not animated, so nothing is sampled.
    EXPECT_EQ((std::size_t)0, usdCamera.GetFocalLengthAttr().GetNumTimeSamples());
}

TEST_F(USDCameraTest, TheNodeIsASourceThatComposesOnlyItsOwnPrim)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));
    EXPECT_EQ(0, camera->getNInputs());
    EXPECT_EQ(0, camera->getEffectInstance()->getNInputs());

    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(stage->GetPrimAtPath(getNodePath(camera)).IsValid());
    EXPECT_EQ((std::size_t)1, stage->GetPseudoRoot().GetAllChildrenNames().size());
    EXPECT_TRUE(stage->GetPrimAtPath(getNodePath(camera)).GetAllChildrenNames().empty());
}

TEST_F(USDCameraTest, AnimatedKnobsAuthorATimeSampleAtEveryProjectFrame)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));
    KnobDouble* focalLength = getDoubleKnob(camera, kUSDCameraParamFocalLength);
    ASSERT_TRUE(focalLength != NULL);
    double first = 0., last = 0.;
    getApp()->getFrameRange(&first, &last);
    ASSERT_LE(first, 1.);
    ASSERT_GE(last, 11.);
    focalLength->setValueAtTime(1., 35., ViewSpec::all(), 0);
    focalLength->setValueAtTime(11., 85., ViewSpec::all(), 0);

    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdGeomCamera usdCamera(stage->GetPrimAtPath(getNodePath(camera)));
    ASSERT_TRUE(bool(usdCamera));
    const PXR_NS::UsdAttribute attribute = usdCamera.GetFocalLengthAttr();
    EXPECT_EQ((std::size_t)(std::floor(last) - std::ceil(first) + 1.), attribute.GetNumTimeSamples());
    // The layer runs at the project rate, so timecodes are frames.
    EXPECT_FLOAT_EQ(0.35f, getFloat(attribute, PXR_NS::UsdTimeCode(1.)));
    EXPECT_FLOAT_EQ((float)(focalLength->getValueAtTime(6.) * 0.01), getFloat(attribute, PXR_NS::UsdTimeCode(6.)));
    EXPECT_FLOAT_EQ(0.85f, getFloat(attribute, PXR_NS::UsdTimeCode(11.)));
    // A knob left alone is still a single default value.
    EXPECT_EQ((std::size_t)0, usdCamera.GetHorizontalApertureAttr().GetNumTimeSamples());
}

TEST_F(USDCameraTest, TheComposedCameraMatchesTheKnobs)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));
    KnobDouble* focalLength = getDoubleKnob(camera, kUSDCameraParamFocalLength);
    KnobDouble* nearKnob = getDoubleKnob(camera, kUSDCameraParamNear);
    KnobDouble* farKnob = getDoubleKnob(camera, kUSDCameraParamFar);
    KnobDouble* translate = getDoubleKnob(camera, kSceneParamTranslate);
    KnobDouble* rotate = getDoubleKnob(camera, kSceneParamRotate);
    ASSERT_TRUE(focalLength && nearKnob && farKnob && translate && rotate);
    focalLength->setValue(25.);
    nearKnob->setValue(1.);
    farKnob->setValue(500.);
    translate->setValue(10., ViewSpec::all(), 0);
    translate->setValue(20., ViewSpec::all(), 1);
    translate->setValue(30., ViewSpec::all(), 2);
    rotate->setValue(90., ViewSpec::all(), 1);

    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdGeomCamera usdCamera(stage->GetPrimAtPath(getNodePath(camera)));
    ASSERT_TRUE(bool(usdCamera));

    // What a look-through reads: the GfCamera at a time.
    const PXR_NS::GfCamera gfCamera = usdCamera.GetCamera(PXR_NS::UsdTimeCode(1.));
    EXPECT_FLOAT_EQ(0.25f, gfCamera.GetFocalLength());
    EXPECT_FLOAT_EQ(0.36f, gfCamera.GetHorizontalAperture());
    EXPECT_FLOAT_EQ(0.24f, gfCamera.GetVerticalAperture());
    EXPECT_NEAR(2. * std::atan(18. / 25.) * 180. / 3.14159265358979323846, gfCamera.GetFieldOfView(PXR_NS::GfCamera::FOVHorizontal), 1e-3);
    EXPECT_FLOAT_EQ(1.f, gfCamera.GetClippingRange().GetMin());
    EXPECT_FLOAT_EQ(500.f, gfCamera.GetClippingRange().GetMax());

    const PXR_NS::GfFrustum frustum = gfCamera.GetFrustum();
    const PXR_NS::GfVec3d position = frustum.GetPosition();
    EXPECT_NEAR(10., position[0], 1e-9);
    EXPECT_NEAR(20., position[1], 1e-9);
    EXPECT_NEAR(30., position[2], 1e-9);
    // A camera looks down -Z; 90 degrees about Y turns that to -X.
    const PXR_NS::GfVec3d view = frustum.ComputeViewDirection();
    EXPECT_NEAR(-1., view[0], 1e-6);
    EXPECT_NEAR(0., view[1], 1e-6);
    EXPECT_NEAR(0., view[2], 1e-6);
}

TEST_F(USDCameraTest, ARelativePrimPathFailsWithANodeError)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));
    KnobString* primPath = dynamic_cast<KnobString*>(camera->getKnobByName(kSceneParamPrimPath).get());
    ASSERT_TRUE(primPath != NULL);
    primPath->setValue(std::string("Camera"));

    ScenePayload payload;
    std::string error;
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeFailed, evaluate(camera, &payload, &error));
    EXPECT_NE(std::string::npos, error.find("absolute prim path")) << error;
    ASSERT_TRUE(camera->hasPersistentMessage());
    QString message;
    int type = 0;
    camera->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeError, type);

    // A valid path clears it.
    primPath->setValue(std::string("/Rig/Camera"));
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(camera, &payload, &error)) << error;
    EXPECT_FALSE(camera->hasPersistentMessage());
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Rig/Camera")).IsValid());
}

TEST_F(USDCameraTest, ThePrimPathFollowsTheNodeNameUntilEdited)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));
    KnobString* primPath = dynamic_cast<KnobString*>(camera->getKnobByName(kSceneParamPrimPath).get());
    ASSERT_TRUE(primPath != NULL);
    EXPECT_EQ("/" + camera->getScriptName_mt_safe(), primPath->getValue());
    EXPECT_EQ(0u, primPath->getValue().find("/USDCamera"));

    // A path still at its default follows a rename, and the stage follows the path.
    camera->setScriptName("Hero");
    EXPECT_EQ(std::string("/Hero"), primPath->getValue());
    EXPECT_EQ(std::string("/Hero"), primPath->getDefaultValue(0));
    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(bool(PXR_NS::UsdGeomCamera(stage->GetPrimAtPath(PXR_NS::SdfPath("/Hero")))));

    // An edited path stays; only the default moves.
    primPath->setValue(std::string("/Shot/Cam"));
    camera->setScriptName("Hero2");
    EXPECT_EQ(std::string("/Shot/Cam"), primPath->getValue());
    EXPECT_EQ(std::string("/Hero2"), primPath->getDefaultValue(0));

    // Each node of a kind gets its own default prim.
    NodePtr prim = createNode(QString::fromUtf8(PLUGINID_NATRON_USDXFORMPRIM));
    NodePtr otherPrim = createNode(QString::fromUtf8(PLUGINID_NATRON_USDXFORMPRIM));
    ASSERT_TRUE(prim && otherPrim);
    EXPECT_NE(getNodePath(prim), getNodePath(otherPrim));
    EXPECT_EQ(getNodePath(prim).GetString(), dynamic_cast<KnobString*>(prim->getKnobByName(kSceneParamPrimPath).get())->getValue());
}

TEST_F(USDCameraTest, AFileCameraFollowsTheFilesWorldTransformAndLens)
{
    NodePtr camera = createFileCamera(kTrackedCamera);
    ASSERT_TRUE(bool(camera));
    double first = 0., last = 0.;
    getApp()->getFrameRange(&first, &last);
    ASSERT_LE(first, 1.);
    ASSERT_GE(last, 10.);

    // The menu lists the file's cameras, the first selected.
    KnobChoice* cameraPrim = dynamic_cast<KnobChoice*>(camera->getKnobByName(kUSDCameraParamCameraPrim).get());
    ASSERT_TRUE(cameraPrim != NULL);
    EXPECT_EQ(2, cameraPrim->getNumEntries());
    EXPECT_EQ(std::string("/Track/Cam"), cameraPrim->getActiveEntry().id);

    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(camera->hasPersistentMessage());
    PXR_NS::UsdGeomCamera usdCamera(stage->GetPrimAtPath(getNodePath(camera)));
    ASSERT_TRUE(bool(usdCamera));
    // Only the camera: its ancestors are flattened into one op.
    EXPECT_EQ((std::size_t)1, stage->GetPseudoRoot().GetAllChildrenNames().size());
    bool resetsXformStack = false;
    const std::vector<PXR_NS::UsdGeomXformOp> ops = usdCamera.GetOrderedXformOps(&resetsXformStack);
    ASSERT_EQ((std::size_t)1, ops.size());
    EXPECT_EQ(PXR_NS::UsdGeomXformOp::TypeTransform, ops[0].GetOpType());

    PXR_NS::UsdStageRefPtr fileStage = PXR_NS::UsdStage::Open(kTrackedCamera);
    ASSERT_TRUE(bool(fileStage));
    PXR_NS::UsdGeomCamera fileCamera = getFileCamera(fileStage, "/Track/Cam");
    ASSERT_TRUE(bool(fileCamera));
    // The project and the file both run at 24 frames per second, so frame f is timecode f in both.
    for (double frame : { 1., 10. }) {
        const PXR_NS::UsdTimeCode time(frame);
        expectSameMatrix(fileCamera.ComputeLocalToWorldTransform(time), usdCamera.ComputeLocalToWorldTransform(time), "world transform");
        EXPECT_FLOAT_EQ(getFloat(fileCamera.GetFocalLengthAttr(), time), getFloat(usdCamera.GetFocalLengthAttr(), time)) << frame;
    }
    EXPECT_FLOAT_EQ(0.35f, getFloat(usdCamera.GetFocalLengthAttr(), PXR_NS::UsdTimeCode(1.)));
    EXPECT_FLOAT_EQ(0.5f, getFloat(usdCamera.GetFocalLengthAttr(), PXR_NS::UsdTimeCode(10.)));
    // Still values stay single defaults.
    EXPECT_EQ((std::size_t)0, usdCamera.GetHorizontalApertureAttr().GetNumTimeSamples());
    EXPECT_FLOAT_EQ(0.36f, getFloat(usdCamera.GetHorizontalApertureAttr()));
    PXR_NS::GfVec2f clipping;
    ASSERT_TRUE(usdCamera.GetClippingRangeAttr().Get(&clipping));
    EXPECT_FLOAT_EQ(0.1f, clipping[0]);
    EXPECT_FLOAT_EQ(1000.f, clipping[1]);
}

TEST_F(USDCameraTest, TheFrameOffsetAndTheCameraPrimChooseWhatIsRead)
{
    NodePtr camera = createFileCamera(kTrackedCamera);
    ASSERT_TRUE(bool(camera));
    PXR_NS::UsdStageRefPtr fileStage = PXR_NS::UsdStage::Open(kTrackedCamera);
    ASSERT_TRUE(bool(fileStage));

    // Frame 1 reads the file at 1 + 9.
    KnobDouble* frameOffset = getDoubleKnob(camera, kUSDCameraParamFrameOffset);
    ASSERT_TRUE(frameOffset != NULL);
    frameOffset->setValue(9.);
    {
        PXR_NS::UsdStageRefPtr stage = composeNode(camera);
        ASSERT_TRUE(bool(stage));
        PXR_NS::UsdGeomCamera usdCamera(stage->GetPrimAtPath(getNodePath(camera)));
        ASSERT_TRUE(bool(usdCamera));
        expectSameMatrix(getFileCamera(fileStage, "/Track/Cam").ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(10.)),
                         usdCamera.ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(1.)), "offset world transform");
        EXPECT_FLOAT_EQ(0.5f, getFloat(usdCamera.GetFocalLengthAttr(), PXR_NS::UsdTimeCode(1.)));
    }

    KnobChoice* cameraPrim = dynamic_cast<KnobChoice*>(camera->getKnobByName(kUSDCameraParamCameraPrim).get());
    ASSERT_TRUE(cameraPrim != NULL);
    cameraPrim->setValueFromID("/Witness", 0);
    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdGeomCamera usdCamera(stage->GetPrimAtPath(getNodePath(camera)));
    ASSERT_TRUE(bool(usdCamera));
    EXPECT_FLOAT_EQ(0.85f, getFloat(usdCamera.GetFocalLengthAttr()));
    const PXR_NS::GfVec3d position = usdCamera.ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(1.)).ExtractTranslation();
    EXPECT_NEAR(0., position[0], 1e-9);
    EXPECT_NEAR(1., position[1], 1e-9);
    EXPECT_NEAR(20., position[2], 1e-9);
}

TEST_F(USDCameraTest, AMissingFileFailsWithANodeError)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("missing.usda")).toStdString();
    NodePtr camera = createFileCamera(path);
    ASSERT_TRUE(bool(camera));

    ScenePayload payload;
    std::string error;
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeFailed, evaluate(camera, &payload, &error));
    EXPECT_NE(std::string::npos, error.find("does not exist")) << error;
    ASSERT_TRUE(camera->hasPersistentMessage());
    EXPECT_NE(std::string::npos, getErrorMessage(camera).find("missing.usda"));
}

TEST_F(USDCameraTest, ReloadFollowsTheRewrittenFileAndAMissingCameraErrors)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("tracked.usda")).toStdString();
    const std::string original = readFile(kTrackedCamera);
    ASSERT_FALSE(original.empty());
    writeFile(path, original);
    NodePtr camera = createFileCamera(path);
    ASSERT_TRUE(bool(camera));
    {
        PXR_NS::UsdStageRefPtr stage = composeNode(camera);
        ASSERT_TRUE(bool(stage));
        EXPECT_FLOAT_EQ(0.5f, getFloat(PXR_NS::UsdGeomCamera(stage->GetPrimAtPath(getNodePath(camera))).GetFocalLengthAttr(), PXR_NS::UsdTimeCode(10.)));
    }

    writeFile(path, replaceOnce(original, "10: 0.5,", "10: 0.7,"));
    pressReload(camera);
    {
        PXR_NS::UsdStageRefPtr stage = composeNode(camera);
        ASSERT_TRUE(bool(stage));
        EXPECT_FLOAT_EQ(0.7f, getFloat(PXR_NS::UsdGeomCamera(stage->GetPrimAtPath(getNodePath(camera))).GetFocalLengthAttr(), PXR_NS::UsdTimeCode(10.)));
    }

    // The selected camera stays selected when it is gone, so the node reports it.
    writeFile(path, replaceOnce(original, "def Camera \"Cam\"", "def Camera \"Shot\""));
    pressReload(camera);
    ScenePayload payload;
    std::string error;
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeFailed, evaluate(camera, &payload, &error));
    EXPECT_NE(std::string::npos, error.find("/Track/Cam")) << error;
    ASSERT_TRUE(camera->hasPersistentMessage());
    EXPECT_NE(std::string::npos, getErrorMessage(camera).find("/Track/Cam"));
}

TEST_F(USDCameraTest, ReloadRereadsASublayerOfTheFile)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string rootPath = dir.filePath(QString::fromUtf8("root.usda")).toStdString();
    const std::string sublayerPath = dir.filePath(QString::fromUtf8("tracked.usda")).toStdString();
    const std::string original = readFile(kTrackedCamera);
    ASSERT_FALSE(original.empty());
    writeFile(sublayerPath, original);
    writeFile(rootPath, "#usda 1.0\n(\n    defaultPrim = \"Track\"\n    timeCodesPerSecond = 24\n    subLayers = [@./tracked.usda@]\n)\n");
    NodePtr camera = createFileCamera(rootPath);
    ASSERT_TRUE(bool(camera));
    {
        PXR_NS::UsdStageRefPtr stage = composeNode(camera);
        ASSERT_TRUE(bool(stage));
        EXPECT_FLOAT_EQ(0.5f, getFloat(PXR_NS::UsdGeomCamera(stage->GetPrimAtPath(getNodePath(camera))).GetFocalLengthAttr(), PXR_NS::UsdTimeCode(10.)));
    }

    writeFile(sublayerPath, replaceOnce(original, "10: 0.5,", "10: 0.7,"));
    pressReload(camera);
    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    EXPECT_FLOAT_EQ(0.7f, getFloat(PXR_NS::UsdGeomCamera(stage->GetPrimAtPath(getNodePath(camera))).GetFocalLengthAttr(), PXR_NS::UsdTimeCode(10.)));
}

TEST_F(USDCameraTest, TheFileKnobLeavesReloadToTheReloadButton)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));
    KnobFile* file = dynamic_cast<KnobFile*>(camera->getKnobByName(kUSDCameraParamFile).get());
    ASSERT_TRUE(file != NULL);
    EXPECT_FALSE(file->showsReloadButton());
    EXPECT_EQ(camera->getKnobByName(kUSDCameraParamReload), file->getReloadButton());
}

namespace {
std::vector<std::string>
childNames(const KnobIPtr& container)
{
    std::vector<KnobIPtr> children;
    if (KnobPage* page = dynamic_cast<KnobPage*>(container.get())) {
        children = page->getChildren();
    } else if (KnobGroup* group = dynamic_cast<KnobGroup*>(container.get())) {
        children = group->getChildren();
    }
    std::vector<std::string> names;
    for (const KnobIPtr& child : children) {
        names.push_back(child->getName());
    }

    return names;
}

struct GroupSpec {
    const char* name;
    const char* label;
    bool opened;
    std::vector<std::string> children;
};

std::vector<std::string>
lensDistortionChildren()
{
    std::vector<std::string> names = { kUSDCameraParamLensDistortion, kUSDCameraParamLensName, "model" };
    for (const LensModelParams::ParamDef& def : LensModelParams::paramDefs()) {
        names.push_back(def.name);
    }
    names.push_back(kSceneLensAttrUseCameraIntrinsics);
    names.push_back(kSceneLensAttrReferenceSize);
    names.push_back(kSceneLensAttrPixelAspectRatio);

    return names;
}
} // namespace

TEST_F(USDCameraTest, EveryKnobIsOnItsTabAndInItsGroupInOrder)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));

    struct PageSpec {
        const char* name;
        // Empty for the Controls page, found through the prim path it holds.
        std::vector<std::string> children;
        std::vector<GroupSpec> groups;
    };
    const std::vector<PageSpec> pages = {
        { "", { kSceneParamPrimPath, kUSDCameraGroupFile, kUSDCameraGroupTransform }, { { kUSDCameraGroupFile, "File", true, { kUSDCameraParamReadFromFile, kUSDCameraParamFile, kUSDCameraParamReload, kUSDCameraParamCameraPrim, kUSDCameraParamFrameOffset } }, { kUSDCameraGroupTransform, "Transform", true, { kUSDCameraParamEditTransform, kSceneParamTranslate, kSceneParamRotate, kSceneParamScale, kSceneParamUniformScale, kSceneParamRotateOrder } } } },
        { kUSDCameraPageLens, { kUSDCameraParamEditLens, kUSDCameraParamProjection, kUSDCameraParamFocalLength, kUSDCameraGroupAperture, kUSDCameraGroupDepthOfField, kUSDCameraGroupClipping, kUSDCameraGroupLensDistortion }, { { kUSDCameraGroupAperture, "Aperture", true, { kUSDCameraParamHorizontalAperture, kUSDCameraParamVerticalAperture, kUSDCameraParamHorizontalApertureOffset, kUSDCameraParamVerticalApertureOffset } }, { kUSDCameraGroupDepthOfField, "Depth Of Field", true, { kUSDCameraParamFStop, kUSDCameraParamFocusDistance } }, { kUSDCameraGroupClipping, "Clipping", false, { kUSDCameraParamEditClipping, kUSDCameraParamNear, kUSDCameraParamFar } }, { kUSDCameraGroupLensDistortion, "Lens Distortion Settings", false, lensDistortionChildren() } } },
        { kUSDCameraPageShutterAndExposure, { kUSDCameraGroupShutter, kUSDCameraGroupExposure }, { { kUSDCameraGroupShutter, "Shutter", true, { kUSDCameraParamEditShutter, kUSDCameraParamShutter, kUSDCameraParamShutterPosition, kUSDCameraParamShutterOpen, kUSDCameraParamShutterClose } }, { kUSDCameraGroupExposure, "Exposure", true, { kUSDCameraParamEditExposure, kUSDCameraParamExposure, kUSDCameraParamExposureTime, kUSDCameraParamExposureIso, kUSDCameraParamExposureFStop, kUSDCameraParamExposureResponsivity } } } },
    };
    for (const PageSpec& spec : pages) {
        KnobIPtr page = std::string(spec.name).empty() ? camera->getKnobByName(kSceneParamPrimPath)->getParentKnob() : camera->getKnobByName(spec.name);
        ASSERT_TRUE(bool(page)) << spec.name;
        ASSERT_TRUE(dynamic_cast<KnobPage*>(page.get()) != NULL) << spec.name;
        EXPECT_EQ(spec.children, childNames(page)) << spec.name;
        for (const GroupSpec& groupSpec : spec.groups) {
            KnobIPtr groupKnob = camera->getKnobByName(groupSpec.name);
            ASSERT_TRUE(bool(groupKnob)) << groupSpec.name;
            KnobGroup* group = dynamic_cast<KnobGroup*>(groupKnob.get());
            ASSERT_TRUE(group != NULL) << groupSpec.name;
            EXPECT_EQ(std::string(groupSpec.label), group->getLabel()) << groupSpec.name;
            EXPECT_EQ(groupSpec.opened, group->getDefaultValue(0)) << groupSpec.name;
            EXPECT_EQ(groupSpec.children, childNames(groupKnob)) << groupSpec.name;
            for (const std::string& childName : groupSpec.children) {
                KnobIPtr child = camera->getKnobByName(childName);
                ASSERT_TRUE(bool(child)) << childName;
                EXPECT_EQ(groupKnob, child->getParentKnob()) << childName;
            }
        }
    }
}

TEST_F(USDCameraTest, TheKnobsShowTheFilesValuesUntilAGroupIsEdited)
{
    NodePtr camera = createFileCamera(kTrackedCamera);
    ASSERT_TRUE(bool(camera));
    const double frame = getApp()->getTimeLine()->currentFrame();
    PXR_NS::UsdStageRefPtr fileStage = PXR_NS::UsdStage::Open(kTrackedCamera);
    ASSERT_TRUE(bool(fileStage));
    PXR_NS::UsdGeomCamera fileCamera = getFileCamera(fileStage, "/Track/Cam");
    ASSERT_TRUE(bool(fileCamera));
    // Meters, so a camera unit is 100 mm.
    const double fileFocal = 100. * getFloat(fileCamera.GetFocalLengthAttr(), PXR_NS::UsdTimeCode(frame));

    KnobDouble* focalLength = getDoubleKnob(camera, kUSDCameraParamFocalLength);
    KnobDouble* translate = getDoubleKnob(camera, kSceneParamTranslate);
    KnobDouble* farKnob = getDoubleKnob(camera, kUSDCameraParamFar);
    ASSERT_TRUE(focalLength && translate && farKnob);
    EXPECT_NEAR(fileFocal, focalLength->getValue(), 1e-4);
    EXPECT_NEAR(1000., farKnob->getValue(), 1e-3);
    const PXR_NS::GfVec3d position = fileCamera.ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(frame)).ExtractTranslation();
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(position[i], translate->getValue(i), 1e-6) << i;
    }
    // Shown, not edited: disabled and keying nothing.
    EXPECT_FALSE(focalLength->isEnabled(0));
    EXPECT_TRUE(focalLength->isHashExempt());
    EXPECT_FALSE(translate->isEnabled(0));

    // Edit starts from the file's value; off restores it.
    setToggle(camera, kUSDCameraParamEditLens, true);
    EXPECT_TRUE(focalLength->isEnabled(0));
    EXPECT_FALSE(focalLength->isHashExempt());
    EXPECT_NEAR(fileFocal, focalLength->getValue(), 1e-4);
    focalLength->setValue(20.);
    setToggle(camera, kUSDCameraParamEditLens, false);
    EXPECT_FALSE(focalLength->isEnabled(0));
    EXPECT_NEAR(fileFocal, focalLength->getValue(), 1e-4);

    // Off the file, every knob is the node's own again.
    setToggle(camera, kUSDCameraParamReadFromFile, false);
    EXPECT_TRUE(focalLength->isEnabled(0));
    EXPECT_FALSE(focalLength->isHashExempt());
    EXPECT_TRUE(translate->isEnabled(0));
}

TEST_F(USDCameraTest, EditingTheLensOverridesOnlyTheLens)
{
    NodePtr camera = createFileCamera(kTrackedCamera);
    ASSERT_TRUE(bool(camera));
    setToggle(camera, kUSDCameraParamEditLens, true);
    KnobDouble* focalLength = getDoubleKnob(camera, kUSDCameraParamFocalLength);
    ASSERT_TRUE(focalLength != NULL);
    focalLength->setValue(20.);

    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdGeomCamera usdCamera(stage->GetPrimAtPath(getNodePath(camera)));
    ASSERT_TRUE(bool(usdCamera));
    PXR_NS::UsdStageRefPtr fileStage = PXR_NS::UsdStage::Open(kTrackedCamera);
    ASSERT_TRUE(bool(fileStage));
    PXR_NS::UsdGeomCamera fileCamera = getFileCamera(fileStage, "/Track/Cam");
    ASSERT_TRUE(bool(fileCamera));

    // The file's focal length is 0.5 at frame 10; the knob's 20 mm replaces it at every frame.
    EXPECT_EQ((std::size_t)0, usdCamera.GetFocalLengthAttr().GetNumTimeSamples());
    EXPECT_FLOAT_EQ(0.2f, getFloat(usdCamera.GetFocalLengthAttr(), PXR_NS::UsdTimeCode(10.)));
    EXPECT_FLOAT_EQ(0.36f, getFloat(usdCamera.GetHorizontalApertureAttr(), PXR_NS::UsdTimeCode(10.)));
    // The clipping and the transform still come from the file.
    PXR_NS::GfVec2f clipping;
    ASSERT_TRUE(usdCamera.GetClippingRangeAttr().Get(&clipping));
    EXPECT_FLOAT_EQ(1000.f, clipping[1]);
    for (double frame : { 1., 10. }) {
        const PXR_NS::UsdTimeCode time(frame);
        expectSameMatrix(fileCamera.ComputeLocalToWorldTransform(time), usdCamera.ComputeLocalToWorldTransform(time), "world transform");
    }
}

TEST_F(USDCameraTest, EditingTheLensKeepsTheFilesSamplesOfTheAttributesLeftAlone)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("tracked.usda")).toStdString();
    const std::string original = readFile(kTrackedCamera);
    ASSERT_FALSE(original.empty());
    writeFile(path, replaceOnce(original, "float horizontalAperture = 0.36", "float horizontalAperture.timeSamples = {\n            1: 0.36,\n            10: 0.4,\n        }"));
    NodePtr camera = createFileCamera(path);
    ASSERT_TRUE(bool(camera));
    setToggle(camera, kUSDCameraParamEditLens, true);
    KnobDouble* focalLength = getDoubleKnob(camera, kUSDCameraParamFocalLength);
    ASSERT_TRUE(focalLength != NULL);
    focalLength->setValue(20.);

    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdGeomCamera usdCamera(stage->GetPrimAtPath(getNodePath(camera)));
    ASSERT_TRUE(bool(usdCamera));
    EXPECT_EQ((std::size_t)0, usdCamera.GetFocalLengthAttr().GetNumTimeSamples());
    EXPECT_FLOAT_EQ(0.2f, getFloat(usdCamera.GetFocalLengthAttr(), PXR_NS::UsdTimeCode(10.)));
    // The file's animation is resampled at every project frame, as for a group left unedited.
    double first = 0., last = 0.;
    getApp()->getFrameRange(&first, &last);
    ASSERT_LE(first, 1.);
    ASSERT_GE(last, 10.);
    const PXR_NS::UsdAttribute aperture = usdCamera.GetHorizontalApertureAttr();
    EXPECT_EQ((std::size_t)(std::floor(last) - std::ceil(first) + 1.), aperture.GetNumTimeSamples());
    EXPECT_FLOAT_EQ(0.36f, getFloat(aperture, PXR_NS::UsdTimeCode(1.)));
    EXPECT_FLOAT_EQ(0.4f, getFloat(aperture, PXR_NS::UsdTimeCode(10.)));
    EXPECT_NEAR(0.36 + 0.04 * 4. / 9., getFloat(aperture, PXR_NS::UsdTimeCode(5.)), 1e-6);
}

TEST_F(USDCameraTest, ShowingTheFilesValuesKeepsTheUsersAnimation)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));
    KnobDouble* focalLength = getDoubleKnob(camera, kUSDCameraParamFocalLength);
    ASSERT_TRUE(focalLength != NULL);
    focalLength->setValueAtTime(1., 35., ViewSpec::all(), 0);
    focalLength->setValueAtTime(11., 85., ViewSpec::all(), 0);

    KnobFile* file = dynamic_cast<KnobFile*>(camera->getKnobByName(kUSDCameraParamFile).get());
    KnobBool* readFromFile = dynamic_cast<KnobBool*>(camera->getKnobByName(kUSDCameraParamReadFromFile).get());
    ASSERT_TRUE(file && readFromFile);
    file->setValue(kTrackedCamera);
    readFromFile->setValue(true);

    EXPECT_TRUE(focalLength->isAnimated(0));
    EXPECT_NEAR(85., focalLength->getValueAtTime(11.), 1e-6);
}

TEST_F(USDCameraTest, EditingTheTransformMovesTheFileCameraInItsOwnSpace)
{
    NodePtr camera = createFileCamera(kTrackedCamera);
    ASSERT_TRUE(bool(camera));
    setToggle(camera, kUSDCameraParamEditTransform, true);
    KnobDouble* translate = getDoubleKnob(camera, kSceneParamTranslate);
    ASSERT_TRUE(translate != NULL);
    // The knobs start at no change, not at the file's transform they showed.
    for (int i = 0; i < 3; ++i) {
        EXPECT_DOUBLE_EQ(0., translate->getValue(i)) << i;
    }
    EXPECT_TRUE(translate->isEnabled(0));
    // One unit back along the camera's own Z.
    translate->setValue(1., ViewSpec::all(), 2);

    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdGeomCamera usdCamera(stage->GetPrimAtPath(getNodePath(camera)));
    ASSERT_TRUE(bool(usdCamera));
    PXR_NS::UsdStageRefPtr fileStage = PXR_NS::UsdStage::Open(kTrackedCamera);
    ASSERT_TRUE(bool(fileStage));
    PXR_NS::UsdGeomCamera fileCamera = getFileCamera(fileStage, "/Track/Cam");
    ASSERT_TRUE(bool(fileCamera));
    PXR_NS::GfMatrix4d offset(1.);
    offset.SetTranslate(PXR_NS::GfVec3d(0., 0., 1.));
    for (double frame : { 1., 10. }) {
        const PXR_NS::UsdTimeCode time(frame);
        // Gf matrices multiply row vectors: the offset applies first, in the camera's space.
        expectSameMatrix(offset * fileCamera.ComputeLocalToWorldTransform(time), usdCamera.ComputeLocalToWorldTransform(time), "offset world transform");
    }
}

TEST_F(USDCameraTest, TheShutterDefaultsToAQuarterFrameEachSideAsDoubles)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));

    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdGeomCamera usdCamera(stage->GetPrimAtPath(getNodePath(camera)));
    ASSERT_TRUE(bool(usdCamera));
    const PXR_NS::UsdAttribute open = usdCamera.GetShutterOpenAttr();
    const PXR_NS::UsdAttribute close = usdCamera.GetShutterCloseAttr();
    EXPECT_TRUE(open.HasAuthoredValue());
    EXPECT_TRUE(close.HasAuthoredValue());
    EXPECT_EQ(PXR_NS::SdfValueTypeNames->Double, open.GetTypeName());
    EXPECT_EQ(PXR_NS::SdfValueTypeNames->Double, close.GetTypeName());
    double openValue = 0., closeValue = 0.;
    ASSERT_TRUE(open.Get(&openValue));
    ASSERT_TRUE(close.Get(&closeValue));
    EXPECT_DOUBLE_EQ(-0.25, openValue);
    EXPECT_DOUBLE_EQ(0.25, closeValue);
    EXPECT_EQ((std::size_t)0, open.GetNumTimeSamples());
    EXPECT_FALSE(camera->hasPersistentMessage());
}

TEST_F(USDCameraTest, AnAnimatedShutterAuthorsTimeSamples)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));
    KnobDouble* shutter = getDoubleKnob(camera, kUSDCameraParamShutter);
    ASSERT_TRUE(shutter != NULL);
    double first = 0., last = 0.;
    getApp()->getFrameRange(&first, &last);
    ASSERT_LE(first, 1.);
    ASSERT_GE(last, 11.);
    shutter->setValueAtTime(1., 0.5, ViewSpec::all(), 0);
    shutter->setValueAtTime(11., 1.5, ViewSpec::all(), 0);

    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdGeomCamera usdCamera(stage->GetPrimAtPath(getNodePath(camera)));
    ASSERT_TRUE(bool(usdCamera));
    const PXR_NS::UsdAttribute open = usdCamera.GetShutterOpenAttr();
    const PXR_NS::UsdAttribute close = usdCamera.GetShutterCloseAttr();
    EXPECT_EQ(PXR_NS::SdfValueTypeNames->Double, close.GetTypeName());
    const std::size_t frames = (std::size_t)(std::floor(last) - std::ceil(first) + 1.);
    EXPECT_EQ(frames, open.GetNumTimeSamples());
    EXPECT_EQ(frames, close.GetNumTimeSamples());
    for (double frame : { 1., 6., 11. }) {
        double openValue = 0., closeValue = 0.;
        ASSERT_TRUE(open.Get(&openValue, PXR_NS::UsdTimeCode(frame)));
        ASSERT_TRUE(close.Get(&closeValue, PXR_NS::UsdTimeCode(frame)));
        EXPECT_DOUBLE_EQ(-0.5 * shutter->getValueAtTime(frame), openValue) << frame;
        EXPECT_DOUBLE_EQ(0.5 * shutter->getValueAtTime(frame), closeValue) << frame;
    }
    double value = 0.;
    ASSERT_TRUE(close.Get(&value, PXR_NS::UsdTimeCode(11.)));
    EXPECT_DOUBLE_EQ(0.75, value);
}

TEST_F(USDCameraTest, AnimatedCustomShutterKnobsAuthorTimeSamples)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));
    KnobChoice* position = dynamic_cast<KnobChoice*>(camera->getKnobByName(kUSDCameraParamShutterPosition).get());
    KnobDouble* shutterClose = getDoubleKnob(camera, kUSDCameraParamShutterClose);
    ASSERT_TRUE(position && shutterClose);
    position->setValue((int)eUSDCameraShutterPositionCustom);
    double first = 0., last = 0.;
    getApp()->getFrameRange(&first, &last);
    ASSERT_LE(first, 1.);
    ASSERT_GE(last, 11.);
    shutterClose->setValueAtTime(1., 0.25, ViewSpec::all(), 0);
    shutterClose->setValueAtTime(11., 0.75, ViewSpec::all(), 0);

    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdGeomCamera usdCamera(stage->GetPrimAtPath(getNodePath(camera)));
    ASSERT_TRUE(bool(usdCamera));
    const PXR_NS::UsdAttribute close = usdCamera.GetShutterCloseAttr();
    EXPECT_EQ((std::size_t)(std::floor(last) - std::ceil(first) + 1.), close.GetNumTimeSamples());
    double value = 0.;
    ASSERT_TRUE(close.Get(&value, PXR_NS::UsdTimeCode(1.)));
    EXPECT_DOUBLE_EQ(0.25, value);
    ASSERT_TRUE(close.Get(&value, PXR_NS::UsdTimeCode(6.)));
    EXPECT_DOUBLE_EQ(shutterClose->getValueAtTime(6.), value);
    ASSERT_TRUE(close.Get(&value, PXR_NS::UsdTimeCode(11.)));
    EXPECT_DOUBLE_EQ(0.75, value);
}

TEST_F(USDCameraTest, TheShutterPositionPlacesTheShutterAgainstTheFrame)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));
    KnobDouble* shutter = getDoubleKnob(camera, kUSDCameraParamShutter);
    KnobChoice* position = dynamic_cast<KnobChoice*>(camera->getKnobByName(kUSDCameraParamShutterPosition).get());
    KnobDouble* shutterOpen = getDoubleKnob(camera, kUSDCameraParamShutterOpen);
    KnobDouble* shutterClose = getDoubleKnob(camera, kUSDCameraParamShutterClose);
    ASSERT_TRUE(shutter && position && shutterOpen && shutterClose);
    EXPECT_DOUBLE_EQ(0.5, shutter->getValue());
    EXPECT_EQ((int)eUSDCameraShutterPositionCentred, position->getValue());
    EXPECT_TRUE(shutter->isEnabled(0));
    EXPECT_FALSE(shutterOpen->isEnabled(0));
    EXPECT_FALSE(shutterClose->isEnabled(0));
    shutter->setValue(1.);

    struct Placement {
        USDCameraShutterPositionEnum position;
        double open;
        double close;
    };
    const Placement placements[] = {
        { eUSDCameraShutterPositionCentred, -0.5, 0.5 },
        { eUSDCameraShutterPositionStart, 0., 1. },
        { eUSDCameraShutterPositionEnd, -1., 0. },
    };
    for (const Placement& placement : placements) {
        position->setValue((int)placement.position);
        // The knobs show what is authored.
        EXPECT_DOUBLE_EQ(placement.open, shutterOpen->getValue()) << placement.position;
        EXPECT_DOUBLE_EQ(placement.close, shutterClose->getValue()) << placement.position;
        PXR_NS::UsdStageRefPtr stage = composeNode(camera);
        ASSERT_TRUE(bool(stage));
        PXR_NS::UsdGeomCamera usdCamera(stage->GetPrimAtPath(getNodePath(camera)));
        ASSERT_TRUE(bool(usdCamera));
        double open = 0., close = 0.;
        ASSERT_TRUE(usdCamera.GetShutterOpenAttr().Get(&open));
        ASSERT_TRUE(usdCamera.GetShutterCloseAttr().Get(&close));
        EXPECT_DOUBLE_EQ(placement.open, open) << placement.position;
        EXPECT_DOUBLE_EQ(placement.close, close) << placement.position;
    }
}

TEST_F(USDCameraTest, CustomAuthorsShutterOpenAndCloseAsTyped)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));
    KnobDouble* shutter = getDoubleKnob(camera, kUSDCameraParamShutter);
    KnobChoice* position = dynamic_cast<KnobChoice*>(camera->getKnobByName(kUSDCameraParamShutterPosition).get());
    KnobDouble* shutterOpen = getDoubleKnob(camera, kUSDCameraParamShutterOpen);
    KnobDouble* shutterClose = getDoubleKnob(camera, kUSDCameraParamShutterClose);
    ASSERT_TRUE(shutter && position && shutterOpen && shutterClose);
    position->setValue((int)eUSDCameraShutterPositionStart);
    position->setValue((int)eUSDCameraShutterPositionCustom);
    // Custom starts from the last placed shutter.
    EXPECT_DOUBLE_EQ(0., shutterOpen->getValue());
    EXPECT_DOUBLE_EQ(0.5, shutterClose->getValue());
    EXPECT_FALSE(shutter->isEnabled(0));
    EXPECT_TRUE(shutterOpen->isEnabled(0));
    EXPECT_TRUE(shutterClose->isEnabled(0));

    shutterOpen->setValue(-0.1);
    shutterClose->setValue(0.3);
    EXPECT_DOUBLE_EQ(0.4, shutter->getValue());
    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdGeomCamera usdCamera(stage->GetPrimAtPath(getNodePath(camera)));
    ASSERT_TRUE(bool(usdCamera));
    double open = 0., close = 0.;
    ASSERT_TRUE(usdCamera.GetShutterOpenAttr().Get(&open));
    ASSERT_TRUE(usdCamera.GetShutterCloseAttr().Get(&close));
    EXPECT_DOUBLE_EQ(-0.1, open);
    EXPECT_DOUBLE_EQ(0.3, close);
}

TEST_F(USDCameraTest, AShutterCloseNotAfterOpenWarns)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));
    KnobChoice* position = dynamic_cast<KnobChoice*>(camera->getKnobByName(kUSDCameraParamShutterPosition).get());
    KnobDouble* shutterOpen = getDoubleKnob(camera, kUSDCameraParamShutterOpen);
    KnobDouble* shutterClose = getDoubleKnob(camera, kUSDCameraParamShutterClose);
    ASSERT_TRUE(position && shutterOpen && shutterClose);
    position->setValue((int)eUSDCameraShutterPositionCustom);
    shutterOpen->setValue(0.);
    shutterClose->setValue(0.);

    ASSERT_TRUE(bool(composeNode(camera)));
    ASSERT_TRUE(camera->hasPersistentMessage());
    QString message;
    int type = 0;
    camera->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("Shutter Close is not after Shutter Open"))) << message.toStdString();

    shutterClose->setValue(0.5);
    ASSERT_TRUE(bool(composeNode(camera)));
    EXPECT_FALSE(camera->hasPersistentMessage());
}

TEST_F(USDCameraTest, AnimatedShutterKnobsThatAreNotAuthoredWarn)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));
    KnobChoice* position = dynamic_cast<KnobChoice*>(camera->getKnobByName(kUSDCameraParamShutterPosition).get());
    KnobDouble* shutterOpen = getDoubleKnob(camera, kUSDCameraParamShutterOpen);
    ASSERT_TRUE(position && shutterOpen);
    position->setValue((int)eUSDCameraShutterPositionCustom);
    shutterOpen->setValueAtTime(1., -0.5, ViewSpec::all(), 0);
    shutterOpen->setValueAtTime(11., -0.1, ViewSpec::all(), 0);
    ASSERT_TRUE(bool(composeNode(camera)));
    EXPECT_FALSE(camera->hasPersistentMessage());

    position->setValue((int)eUSDCameraShutterPositionCentred);
    // Under Custom, Shutter showed close - open at the last edited key, so it is set again here.
    KnobDouble* shutter = getDoubleKnob(camera, kUSDCameraParamShutter);
    ASSERT_TRUE(shutter != NULL);
    shutter->setValue(0.5);
    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdGeomCamera usdCamera(stage->GetPrimAtPath(getNodePath(camera)));
    ASSERT_TRUE(bool(usdCamera));
    double open = 0.;
    ASSERT_TRUE(usdCamera.GetShutterOpenAttr().Get(&open, PXR_NS::UsdTimeCode(1.)));
    EXPECT_DOUBLE_EQ(-0.25, open);
    EXPECT_TRUE(shutterOpen->isAnimated(0)) << "the keys are kept";
    EXPECT_DOUBLE_EQ(-0.5, shutterOpen->getValueAtTime(1., 0)) << "the keys are kept";
    ASSERT_TRUE(camera->hasPersistentMessage());
    QString message;
    int type = 0;
    camera->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("Shutter Open or Close is animated"))) << message.toStdString();
}

TEST_F(USDCameraTest, EditingTheShutterKeepsAnAnimatedShutterPosition)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("tracked.usda")).toStdString();
    const std::string original = readFile(kTrackedCamera);
    ASSERT_FALSE(original.empty());
    writeFile(path, original);
    NodePtr camera = createFileCamera(path);
    ASSERT_TRUE(bool(camera));
    KnobChoice* position = dynamic_cast<KnobChoice*>(camera->getKnobByName(kUSDCameraParamShutterPosition).get());
    ASSERT_TRUE(position != NULL);
    position->setValueAtTime(1., (int)eUSDCameraShutterPositionStart, ViewSpec::all(), 0);
    position->setValueAtTime(11., (int)eUSDCameraShutterPositionEnd, ViewSpec::all(), 0);
    ASSERT_EQ(2, position->getKeyFramesCount(ViewIdx(0), 0));

    setToggle(camera, kUSDCameraParamEditShutter, true);
    EXPECT_EQ(2, position->getKeyFramesCount(ViewIdx(0), 0));
    EXPECT_EQ((int)eUSDCameraShutterPositionStart, position->getValueAtTime(1., 0));
    EXPECT_EQ((int)eUSDCameraShutterPositionEnd, position->getValueAtTime(11., 0));
}

TEST_F(USDCameraTest, AFileCamerasShutterIsKeptUntilTheShutterIsEdited)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("tracked.usda")).toStdString();
    const std::string original = readFile(kTrackedCamera);
    ASSERT_FALSE(original.empty());
    writeFile(path, replaceOnce(original, "float horizontalAperture = 0.36", "float horizontalAperture = 0.36\n        double shutter:open = -0.1\n        double shutter:close = 0.4"));
    NodePtr camera = createFileCamera(path);
    ASSERT_TRUE(bool(camera));
    KnobDouble* shutterOpen = getDoubleKnob(camera, kUSDCameraParamShutterOpen);
    KnobDouble* shutterClose = getDoubleKnob(camera, kUSDCameraParamShutterClose);
    ASSERT_TRUE(shutterOpen && shutterClose);
    // The knobs show the file's shutter, disabled.
    EXPECT_NEAR(-0.1, shutterOpen->getValue(), 1e-9);
    EXPECT_NEAR(0.4, shutterClose->getValue(), 1e-9);
    EXPECT_FALSE(shutterClose->isEnabled(0));

    {
        PXR_NS::UsdStageRefPtr stage = composeNode(camera);
        ASSERT_TRUE(bool(stage));
        PXR_NS::UsdGeomCamera usdCamera(stage->GetPrimAtPath(getNodePath(camera)));
        ASSERT_TRUE(bool(usdCamera));
        double open = 0., close = 0.;
        ASSERT_TRUE(usdCamera.GetShutterOpenAttr().Get(&open, PXR_NS::UsdTimeCode(1.)));
        ASSERT_TRUE(usdCamera.GetShutterCloseAttr().Get(&close, PXR_NS::UsdTimeCode(1.)));
        EXPECT_DOUBLE_EQ(-0.1, open);
        EXPECT_DOUBLE_EQ(0.4, close);
    }

    // Editing the lens leaves the shutter to the file.
    setToggle(camera, kUSDCameraParamEditLens, true);
    EXPECT_FALSE(shutterClose->isEnabled(0));
    {
        PXR_NS::UsdStageRefPtr stage = composeNode(camera);
        ASSERT_TRUE(bool(stage));
        PXR_NS::UsdGeomCamera usdCamera(stage->GetPrimAtPath(getNodePath(camera)));
        ASSERT_TRUE(bool(usdCamera));
        double open = 0., close = 0.;
        ASSERT_TRUE(usdCamera.GetShutterOpenAttr().Get(&open, PXR_NS::UsdTimeCode(1.)));
        ASSERT_TRUE(usdCamera.GetShutterCloseAttr().Get(&close, PXR_NS::UsdTimeCode(1.)));
        EXPECT_DOUBLE_EQ(-0.1, open);
        EXPECT_DOUBLE_EQ(0.4, close);
    }

    // Editing the shutter starts from the file's under Custom, and the knobs then win.
    setToggle(camera, kUSDCameraParamEditShutter, true);
    KnobChoice* position = dynamic_cast<KnobChoice*>(camera->getKnobByName(kUSDCameraParamShutterPosition).get());
    KnobDouble* shutter = getDoubleKnob(camera, kUSDCameraParamShutter);
    ASSERT_TRUE(position && shutter);
    EXPECT_EQ((int)eUSDCameraShutterPositionCustom, position->getValue());
    EXPECT_NEAR(-0.1, shutterOpen->getValue(), 1e-9);
    EXPECT_NEAR(0.5, shutter->getValue(), 1e-9);
    EXPECT_TRUE(shutterClose->isEnabled(0));
    shutterClose->setValue(0.5);
    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdGeomCamera usdCamera(stage->GetPrimAtPath(getNodePath(camera)));
    ASSERT_TRUE(bool(usdCamera));
    double open = 0., close = 0.;
    ASSERT_TRUE(usdCamera.GetShutterOpenAttr().Get(&open, PXR_NS::UsdTimeCode(1.)));
    ASSERT_TRUE(usdCamera.GetShutterCloseAttr().Get(&close, PXR_NS::UsdTimeCode(1.)));
    EXPECT_DOUBLE_EQ(-0.1, open);
    EXPECT_DOUBLE_EQ(0.5, close);
}

TEST_F(USDCameraTest, LensDistortionOffAuthorsNoLens)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));
    KnobBool* toggle = dynamic_cast<KnobBool*>(camera->getKnobByName(kUSDCameraParamLensDistortion).get());
    ASSERT_TRUE(toggle != NULL);
    EXPECT_FALSE(toggle->getValue());

    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(getNodePath(camera));
    ASSERT_TRUE(bool(prim));
    EXPECT_TRUE(prim.GetAllChildrenNames().empty());
    EXPECT_TRUE(SceneLens::candidates(prim).empty());
}

TEST_F(USDCameraTest, AnAnimatedLensParameterResolvesAtTwoTimes)
{
    ASSERT_TRUE(SceneSchemas::registerLensSchema(nullptr));
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));
    setToggle(camera, kUSDCameraParamLensDistortion, true);
    KnobDouble* k1 = getDoubleKnob(camera, kLensDistortionParamK1);
    KnobDouble* k2 = getDoubleKnob(camera, kLensDistortionParamK2);
    ASSERT_TRUE(k1 && k2);
    k1->setValueAtTime(1., 0.125, ViewSpec::all(), 0);
    k1->setValueAtTime(11., 0.25, ViewSpec::all(), 0);
    k2->setValue(-0.0625);

    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::SdfPath cameraPath = getNodePath(camera);
    const std::vector<PXR_NS::UsdPrim> lenses = SceneLens::candidates(stage->GetPrimAtPath(cameraPath));
    ASSERT_EQ((std::size_t)1, lenses.size());
    EXPECT_EQ(cameraPath.AppendChild(PXR_NS::TfToken("lens")), lenses[0].GetPath());

    SceneLens::LensChoice choice;
    SceneLens::LensSample first;
    SceneLens::LensSample last;
    std::string warning;
    std::string error;
    ASSERT_TRUE(SceneLens::resolve(stage, cameraPath, choice, PXR_NS::UsdTimeCode(1.), &first, &warning, &error)) << error;
    ASSERT_TRUE(SceneLens::resolve(stage, cameraPath, choice, PXR_NS::UsdTimeCode(11.), &last, &warning, &error)) << error;
    EXPECT_TRUE(first.active);
    EXPECT_TRUE(last.active);
    EXPECT_EQ(LensModels::eModelNuke, first.model);
    EXPECT_NEAR(0.125, first.params[LensModelParams::eParamK1][0], 1e-6);
    EXPECT_NEAR(0.25, last.params[LensModelParams::eParamK1][0], 1e-6);
    EXPECT_NEAR(-0.0625, first.params[LensModelParams::eParamK2][0], 1e-6);
    EXPECT_NEAR(-0.0625, last.params[LensModelParams::eParamK2][0], 1e-6);
}

TEST_F(USDCameraTest, LensNameNamesTheLensPrim)
{
    ASSERT_TRUE(SceneSchemas::registerLensSchema(nullptr));
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));
    setToggle(camera, kUSDCameraParamLensDistortion, true);
    KnobString* name = dynamic_cast<KnobString*>(camera->getKnobByName(kUSDCameraParamLensName).get());
    ASSERT_TRUE(name != NULL);
    EXPECT_EQ(std::string("lens"), name->getValue());
    name->setValue("plate");

    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(SceneLens::isLens(stage->GetPrimAtPath(getNodePath(camera).AppendChild(PXR_NS::TfToken("plate")))));
}

TEST_F(USDCameraTest, TheLensModelShowsOnlyItsKnobs)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));
    KnobChoice* model = dynamic_cast<KnobChoice*>(camera->getKnobByName("model").get());
    ASSERT_TRUE(model != NULL);
    KnobDouble* k1 = getDoubleKnob(camera, kLensDistortionParamK1);
    KnobDouble* classic = getDoubleKnob(camera, kLensDistortionParam3DEDistortion);
    KnobDouble* panoA = getDoubleKnob(camera, kLensDistortionParamPanoToolsA);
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

namespace {
bool
isAuthored(const PXR_NS::UsdAttribute& attribute)
{
    return attribute && attribute.HasAuthoredValue();
}

// kTrackedCamera's /Track/Cam with exposure -1 and an Exposure Iso keyed 100 at timecode 1 and
// 400 at 10, written to dir.
std::string
writeExposureCamera(const QTemporaryDir& dir)
{
    const std::string path = dir.filePath(QString::fromUtf8("exposed.usda")).toStdString();
    const std::string original = readFile(kTrackedCamera);

    EXPECT_FALSE(original.empty());
    writeFile(path, replaceOnce(original, "float horizontalAperture = 0.36", "float horizontalAperture = 0.36\n        float exposure = -1\n        float exposure:iso.timeSamples = {\n            1: 100,\n            10: 400,\n        }"));

    return path;
}

PXR_NS::UsdGeomCamera
getComposedCamera(const PXR_NS::UsdStageRefPtr& stage,
                  const NodePtr& node)
{
    return PXR_NS::UsdGeomCamera(stage->GetPrimAtPath(getNodePath(node)));
}
} // anonymous namespace

TEST_F(USDCameraTest, AnUntouchedCameraAuthorsNoExposureAttribute)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));
    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdGeomCamera usdCamera = getComposedCamera(stage, camera);
    ASSERT_TRUE(bool(usdCamera));

    EXPECT_FALSE(isAuthored(usdCamera.GetExposureAttr()));
    EXPECT_FALSE(isAuthored(usdCamera.GetExposureTimeAttr()));
    EXPECT_FALSE(isAuthored(usdCamera.GetExposureIsoAttr()));
    EXPECT_FALSE(isAuthored(usdCamera.GetExposureFStopAttr()));
    EXPECT_FALSE(isAuthored(usdCamera.GetExposureResponsivityAttr()));
}

TEST_F(USDCameraTest, TheExposureKnobsDefaultToTheSchemaValues)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));
    const struct {
        const char* name;
        double value;
    } defaults[] = {
        { kUSDCameraParamExposure, 0. },
        { kUSDCameraParamExposureTime, 1. },
        { kUSDCameraParamExposureIso, 100. },
        { kUSDCameraParamExposureFStop, 1. },
        { kUSDCameraParamExposureResponsivity, 1. },
    };
    for (const auto& entry : defaults) {
        KnobDouble* knob = getDoubleKnob(camera, entry.name);
        ASSERT_TRUE(knob != NULL) << entry.name;
        EXPECT_DOUBLE_EQ(entry.value, knob->getValue()) << entry.name;
    }
}

TEST_F(USDCameraTest, WithoutAFileAKnobOffItsDefaultOrAnimatedAuthorsOnlyItsAttribute)
{
    NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
    ASSERT_TRUE(bool(camera));
    KnobDouble* iso = getDoubleKnob(camera, kUSDCameraParamExposureIso);
    KnobDouble* exposure = getDoubleKnob(camera, kUSDCameraParamExposure);
    ASSERT_TRUE(iso && exposure);
    iso->setValue(200.);
    exposure->setValueAtTime(1., -1., ViewSpec::all(), 0);
    exposure->setValueAtTime(11., 1., ViewSpec::all(), 0);

    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdGeomCamera usdCamera = getComposedCamera(stage, camera);
    ASSERT_TRUE(bool(usdCamera));
    EXPECT_FLOAT_EQ(200.f, getFloat(usdCamera.GetExposureIsoAttr()));
    EXPECT_EQ((std::size_t)0, usdCamera.GetExposureIsoAttr().GetNumTimeSamples());
    EXPECT_FALSE(isAuthored(usdCamera.GetExposureTimeAttr()));
    EXPECT_FALSE(isAuthored(usdCamera.GetExposureFStopAttr()));
    EXPECT_FALSE(isAuthored(usdCamera.GetExposureResponsivityAttr()));

    double first = 0., last = 0.;
    getApp()->getFrameRange(&first, &last);
    ASSERT_LE(first, 1.);
    ASSERT_GE(last, 11.);
    const PXR_NS::UsdAttribute attribute = usdCamera.GetExposureAttr();
    EXPECT_EQ((std::size_t)(std::floor(last) - std::ceil(first) + 1.), attribute.GetNumTimeSamples());
    EXPECT_FLOAT_EQ(-1.f, getFloat(attribute, PXR_NS::UsdTimeCode(1.)));
    EXPECT_FLOAT_EQ(1.f, getFloat(attribute, PXR_NS::UsdTimeCode(11.)));
}

TEST_F(USDCameraTest, AFileCamerasExposureSurvivesAndAnUntouchedFileAuthorsNone)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr camera = createFileCamera(writeExposureCamera(dir));
    ASSERT_TRUE(bool(camera));
    KnobDouble* exposure = getDoubleKnob(camera, kUSDCameraParamExposure);
    ASSERT_TRUE(exposure != NULL);
    EXPECT_NEAR(-1., exposure->getValue(), 1e-6);
    EXPECT_FALSE(exposure->isEnabled(0));
    EXPECT_TRUE(exposure->isHashExempt());

    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdGeomCamera usdCamera = getComposedCamera(stage, camera);
    ASSERT_TRUE(bool(usdCamera));
    EXPECT_FLOAT_EQ(-1.f, getFloat(usdCamera.GetExposureAttr(), PXR_NS::UsdTimeCode(5.)));
    EXPECT_EQ((std::size_t)0, usdCamera.GetExposureAttr().GetNumTimeSamples());
    double first = 0., last = 0.;
    getApp()->getFrameRange(&first, &last);
    ASSERT_LE(first, 1.);
    ASSERT_GE(last, 10.);
    const PXR_NS::UsdAttribute iso = usdCamera.GetExposureIsoAttr();
    EXPECT_EQ((std::size_t)(std::floor(last) - std::ceil(first) + 1.), iso.GetNumTimeSamples());
    EXPECT_FLOAT_EQ(100.f, getFloat(iso, PXR_NS::UsdTimeCode(1.)));
    EXPECT_FLOAT_EQ(400.f, getFloat(iso, PXR_NS::UsdTimeCode(10.)));
    EXPECT_NEAR(100. + 300. * 4. / 9., getFloat(iso, PXR_NS::UsdTimeCode(5.)), 1e-3);
    EXPECT_FALSE(isAuthored(usdCamera.GetExposureTimeAttr()));
    EXPECT_FALSE(isAuthored(usdCamera.GetExposureFStopAttr()));
    EXPECT_FALSE(isAuthored(usdCamera.GetExposureResponsivityAttr()));

    NodePtr plain = createFileCamera(kTrackedCamera);
    ASSERT_TRUE(bool(plain));
    PXR_NS::UsdStageRefPtr plainStage = composeNode(plain);
    ASSERT_TRUE(bool(plainStage));
    PXR_NS::UsdGeomCamera plainCamera = getComposedCamera(plainStage, plain);
    ASSERT_TRUE(bool(plainCamera));
    EXPECT_FALSE(isAuthored(plainCamera.GetExposureAttr()));
    EXPECT_FALSE(isAuthored(plainCamera.GetExposureIsoAttr()));
}

TEST_F(USDCameraTest, EditingOneExposureKnobOverridesOnlyThatAttribute)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr camera = createFileCamera(writeExposureCamera(dir));
    ASSERT_TRUE(bool(camera));
    setToggle(camera, kUSDCameraParamEditExposure, true);
    KnobDouble* exposure = getDoubleKnob(camera, kUSDCameraParamExposure);
    KnobDouble* fStop = getDoubleKnob(camera, kUSDCameraParamExposureFStop);
    ASSERT_TRUE(exposure && fStop);
    EXPECT_TRUE(exposure->isEnabled(0));
    EXPECT_NEAR(-1., exposure->getValue(), 1e-6);
    fStop->setValue(2.);

    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdGeomCamera usdCamera = getComposedCamera(stage, camera);
    ASSERT_TRUE(bool(usdCamera));
    EXPECT_FLOAT_EQ(2.f, getFloat(usdCamera.GetExposureFStopAttr()));
    EXPECT_FLOAT_EQ(-1.f, getFloat(usdCamera.GetExposureAttr()));
    EXPECT_FLOAT_EQ(100.f, getFloat(usdCamera.GetExposureIsoAttr(), PXR_NS::UsdTimeCode(1.)));
    EXPECT_FLOAT_EQ(400.f, getFloat(usdCamera.GetExposureIsoAttr(), PXR_NS::UsdTimeCode(10.)));
    EXPECT_FALSE(isAuthored(usdCamera.GetExposureTimeAttr()));
    EXPECT_FALSE(isAuthored(usdCamera.GetExposureResponsivityAttr()));

    // Overriding the file's exposure replaces it, and Edit Exposure off gives the file's back.
    exposure->setValue(3.);
    {
        PXR_NS::UsdStageRefPtr edited = composeNode(camera);
        ASSERT_TRUE(bool(edited));
        PXR_NS::UsdGeomCamera editedCamera = getComposedCamera(edited, camera);
        ASSERT_TRUE(bool(editedCamera));
        EXPECT_FLOAT_EQ(3.f, getFloat(editedCamera.GetExposureAttr()));
    }
    setToggle(camera, kUSDCameraParamEditExposure, false);
    EXPECT_NEAR(-1., exposure->getValue(), 1e-6);
    PXR_NS::UsdStageRefPtr restored = composeNode(camera);
    ASSERT_TRUE(bool(restored));
    PXR_NS::UsdGeomCamera restoredCamera = getComposedCamera(restored, camera);
    ASSERT_TRUE(bool(restoredCamera));
    EXPECT_FLOAT_EQ(-1.f, getFloat(restoredCamera.GetExposureAttr()));
    EXPECT_FALSE(isAuthored(restoredCamera.GetExposureFStopAttr()));
}

TEST_F(USDCameraTest, EditingTheLensLeavesExposureAloneAndEditingExposureLeavesTheLensLocked)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr camera = createFileCamera(writeExposureCamera(dir));
    ASSERT_TRUE(bool(camera));
    KnobDouble* focalLength = getDoubleKnob(camera, kUSDCameraParamFocalLength);
    KnobDouble* exposure = getDoubleKnob(camera, kUSDCameraParamExposure);
    ASSERT_TRUE(focalLength && exposure);

    setToggle(camera, kUSDCameraParamEditLens, true);
    focalLength->setValue(20.);
    EXPECT_FALSE(exposure->isEnabled(0));
    {
        PXR_NS::UsdStageRefPtr stage = composeNode(camera);
        ASSERT_TRUE(bool(stage));
        PXR_NS::UsdGeomCamera usdCamera = getComposedCamera(stage, camera);
        ASSERT_TRUE(bool(usdCamera));
        EXPECT_FLOAT_EQ(0.2f, getFloat(usdCamera.GetFocalLengthAttr(), PXR_NS::UsdTimeCode(10.)));
        EXPECT_FLOAT_EQ(-1.f, getFloat(usdCamera.GetExposureAttr()));
        EXPECT_FLOAT_EQ(400.f, getFloat(usdCamera.GetExposureIsoAttr(), PXR_NS::UsdTimeCode(10.)));
        EXPECT_FALSE(isAuthored(usdCamera.GetExposureFStopAttr()));
    }

    setToggle(camera, kUSDCameraParamEditLens, false);
    setToggle(camera, kUSDCameraParamEditExposure, true);
    EXPECT_TRUE(exposure->isEnabled(0));
    EXPECT_FALSE(focalLength->isEnabled(0));
}

TEST_F(USDCameraTest, AnExposureKnobSetBackToItsDefaultOverridesTheFilesValue)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string constantPath = writeExposureCamera(dir);
    const std::string animatedPath = dir.filePath(QString::fromUtf8("animated.usda")).toStdString();
    writeFile(animatedPath, replaceOnce(readFile(constantPath), "float exposure = -1\n", "float exposure.timeSamples = {\n            1: -1,\n            10: -3,\n        }\n"));

    for (const std::string& path : { constantPath, animatedPath }) {
        SCOPED_TRACE(path);
        NodePtr camera = createFileCamera(path);
        ASSERT_TRUE(bool(camera));
        setToggle(camera, kUSDCameraParamEditExposure, true);
        KnobDouble* exposure = getDoubleKnob(camera, kUSDCameraParamExposure);
        ASSERT_TRUE(exposure != NULL);
        exposure->setValue(0.);

        PXR_NS::UsdStageRefPtr stage = composeNode(camera);
        ASSERT_TRUE(bool(stage));
        PXR_NS::UsdGeomCamera usdCamera = getComposedCamera(stage, camera);
        ASSERT_TRUE(bool(usdCamera));
        ASSERT_TRUE(isAuthored(usdCamera.GetExposureAttr()));
        EXPECT_EQ((std::size_t)0, usdCamera.GetExposureAttr().GetNumTimeSamples());
        EXPECT_FLOAT_EQ(0.f, getFloat(usdCamera.GetExposureAttr()));
        EXPECT_FLOAT_EQ(100.f, getFloat(usdCamera.GetExposureIsoAttr(), PXR_NS::UsdTimeCode(1.)));
        EXPECT_FLOAT_EQ(400.f, getFloat(usdCamera.GetExposureIsoAttr(), PXR_NS::UsdTimeCode(10.)));
        EXPECT_FALSE(isAuthored(usdCamera.GetExposureTimeAttr()));
        EXPECT_FALSE(isAuthored(usdCamera.GetExposureFStopAttr()));
        EXPECT_FALSE(isAuthored(usdCamera.GetExposureResponsivityAttr()));
    }
}

TEST_F(USDCameraTest, EditExposureAloneAuthorsNothingOverAFileWithoutExposure)
{
    NodePtr camera = createFileCamera(kTrackedCamera);
    ASSERT_TRUE(bool(camera));
    setToggle(camera, kUSDCameraParamEditExposure, true);

    PXR_NS::UsdStageRefPtr stage = composeNode(camera);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdGeomCamera usdCamera = getComposedCamera(stage, camera);
    ASSERT_TRUE(bool(usdCamera));
    EXPECT_FALSE(isAuthored(usdCamera.GetExposureAttr()));
    EXPECT_FALSE(isAuthored(usdCamera.GetExposureTimeAttr()));
    EXPECT_FALSE(isAuthored(usdCamera.GetExposureIsoAttr()));
    EXPECT_FALSE(isAuthored(usdCamera.GetExposureFStopAttr()));
    EXPECT_FALSE(isAuthored(usdCamera.GetExposureResponsivityAttr()));
}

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
#include "Global/Macros.h"

#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCamera.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDReference.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING

namespace {
const double kTolerance = 1e-4;
const char* const kTrackedCamera = NATRON_TESTS_FIXTURES_DIR "/scene-camera-tracked.usda";
} // namespace

class CurveNetCameraTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        appPTR->clearAllCaches();
    }

    virtual void TearDown() OVERRIDE
    {
        appPTR->clearAllCaches();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr create(const std::string& pluginId,
                   const NodeCollectionPtr& collection,
                   const std::string& name)
    {
        CreateNodeArgs args(pluginId, collection);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        const NodePtr node = getApp()->createNode(args);
        EXPECT_TRUE(node != nullptr) << pluginId;
        if (node) {
            node->setScriptName(name);
        }

        return node;
    }

    // A Camera node over frames first to last, in a network of its own, reading source.
    NodePtr createReader(const std::string& source,
                         double first,
                         double last)
    {
        const NodePtr network = create(PLUGINID_NATRON_CURVENETWORK, getApp()->getProject(), "Net");
        if (!network) {
            return NodePtr();
        }
        const NodePtr reader = create(PLUGINID_CURVE_CAMERA, std::dynamic_pointer_cast<NodeCollection>(network->getEffectInstance()), "Reader");
        if (!effectOf(reader)) {
            return NodePtr();
        }
        KnobChoice* const range = dynamic_cast<KnobChoice*>(attribute(reader, kCurveNetNodeParamRange).get());
        KnobDouble* const start = dynamic_cast<KnobDouble*>(attribute(reader, kCurveNetNodeParamStart).get());
        KnobDouble* const end = dynamic_cast<KnobDouble*>(attribute(reader, kCurveNetNodeParamEnd).get());
        KnobString* const sourceKnob = dynamic_cast<KnobString*>(attribute(reader, kCurveNetCameraParamSource).get());
        EXPECT_TRUE(range && start && end && sourceKnob);
        if (!range || !start || !end || !sourceKnob) {
            return NodePtr();
        }
        range->setValue((int)CurveNetRangeMode::Custom);
        start->setValue(first);
        end->setValue(last);
        sourceKnob->setValue(source);
        pumpPosted();

        return reader;
    }

    static CurveNetCamera* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<CurveNetCamera*>(node->getEffectInstance().get()) : nullptr;
    }

    static KnobIPtr attribute(const NodePtr& node,
                              const std::string& name)
    {
        return effectOf(node)->getAttributeKnob(name);
    }

    static void pumpPosted()
    {
        for (int i = 0; i < 20; ++i) {
            QCoreApplication::processEvents();
        }
    }

    static bool cook(const NodePtr& node,
                     CurveNetSampleSet* set,
                     std::string* error)
    {
        CurveNetCookSettings settings;
        if (!effectOf(node)->resolveCookSettings(&settings, error)) {
            return false;
        }

        return effectOf(node)->cook(CurveNetCookContext(settings), set, error);
    }

    static std::vector<double> samplesOf(const CurveNetSampleSet& set,
                                         const std::string& name)
    {
        const auto* const curve = set.find(name);

        return curve ? curve->samples() : std::vector<double>();
    }

    // The sample of name at its first frame.
    static double firstOf(const CurveNetSampleSet& set,
                          const std::string& name)
    {
        const std::vector<double> samples = samplesOf(set, name);
        EXPECT_FALSE(samples.empty()) << name;

        return samples.empty() ? NAN : samples.front();
    }

    static void setDouble(const NodePtr& node,
                          const char* name,
                          const std::vector<double>& values)
    {
        KnobDouble* const knob = dynamic_cast<KnobDouble*>(node->getKnobByName(name).get());
        ASSERT_TRUE(knob != nullptr) << name;
        for (std::size_t d = 0; d < values.size(); ++d) {
            knob->setValue(values[d], ViewSpec::all(), (int)d);
        }
    }
};

TEST_F(CurveNetCameraTest, MatchesUSDCameraKnobs)
{
    const NodePtr camera = create(PLUGINID_NATRON_USDCAMERA, getApp()->getProject(), "Cam");
    ASSERT_TRUE(bool(camera));
    setDouble(camera, kSceneParamTranslate, { 1., 2., 3. });
    setDouble(camera, kSceneParamRotate, { 10., 20., 30. });
    setDouble(camera, kUSDCameraParamFocalLength, { 35. });
    setDouble(camera, kUSDCameraParamHorizontalAperture, { 30. });
    setDouble(camera, kUSDCameraParamVerticalAperture, { 20. });
    setDouble(camera, kUSDCameraParamHorizontalApertureOffset, { 1. });
    setDouble(camera, kUSDCameraParamVerticalApertureOffset, { 2. });
    setDouble(camera, kUSDCameraParamNear, { 0.5 });
    setDouble(camera, kUSDCameraParamFar, { 500. });

    const NodePtr reader = createReader("Cam", 1., 3.);
    ASSERT_TRUE(bool(reader));
    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(reader, &set, &error)) << error;

    const std::pair<const char*, double> expected[] = {
        { "translate_x", 1. },
        { "translate_y", 2. },
        { "translate_z", 3. },
        { "rotate_x", 10. },
        { "rotate_y", 20. },
        { "rotate_z", 30. },
        { "scale_x", 1. },
        { "scale_y", 1. },
        { "scale_z", 1. },
        { "focalLength", 35. },
        { "horizontalAperture", 30. },
        { "verticalAperture", 20. },
        { "horizontalApertureOffset", 1. },
        { "verticalApertureOffset", 2. },
        { "near", 0.5 },
        { "far", 500. },
    };
    for (const std::pair<const char*, double>& value : expected) {
        const std::vector<double> samples = samplesOf(set, value.first);
        ASSERT_EQ((std::size_t)3, samples.size()) << value.first;
        for (double sample : samples) {
            EXPECT_NEAR(value.second, sample, kTolerance) << value.first;
        }
    }
}

TEST_F(CurveNetCameraTest, ParentXformIncluded)
{
    // The fixture's camera sits under an Xform translated by (1, 2, 3), turned 30 degrees about
    // Y and scaled by 2; at frame 1 the camera itself is only moved 5 along Z.
    const NodePtr reference = create(PLUGINID_NATRON_USDREFERENCE, getApp()->getProject(), "Rig");
    ASSERT_TRUE(bool(reference));
    KnobFile* const file = dynamic_cast<KnobFile*>(reference->getKnobByName(kUSDReferenceParamFile).get());
    ASSERT_TRUE(file != nullptr);
    file->setValue(std::string(kTrackedCamera));

    const NodePtr reader = createReader("Rig", 1., 1.);
    ASSERT_TRUE(bool(reader));
    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(reader, &set, &error)) << error;

    const double half = 0.5;
    const double cos30 = std::sqrt(3.) / 2.;
    EXPECT_NEAR(1. + 10. * half, firstOf(set, "translate_x"), kTolerance);
    EXPECT_NEAR(2., firstOf(set, "translate_y"), kTolerance);
    EXPECT_NEAR(3. + 10. * cos30, firstOf(set, "translate_z"), kTolerance);
    EXPECT_NEAR(0., firstOf(set, "rotate_x"), kTolerance);
    EXPECT_NEAR(30., firstOf(set, "rotate_y"), kTolerance);
    EXPECT_NEAR(0., firstOf(set, "rotate_z"), kTolerance);
    for (const char* axis : { "scale_x", "scale_y", "scale_z" }) {
        EXPECT_NEAR(2., firstOf(set, axis), kTolerance) << axis;
    }
}

TEST_F(CurveNetCameraTest, RotationUnwraps)
{
    const NodePtr camera = create(PLUGINID_NATRON_USDCAMERA, getApp()->getProject(), "Cam");
    ASSERT_TRUE(bool(camera));
    KnobDouble* const rotate = dynamic_cast<KnobDouble*>(camera->getKnobByName(kSceneParamRotate).get());
    ASSERT_TRUE(rotate != nullptr);
    rotate->setValueAtTime(1., 170., ViewSpec::all(), 1);
    rotate->setValueAtTime(5., 190., ViewSpec::all(), 1);

    const NodePtr reader = createReader("Cam", 1., 5.);
    ASSERT_TRUE(bool(reader));
    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(reader, &set, &error)) << error;

    const std::vector<double> turn = samplesOf(set, "rotate_y");
    ASSERT_EQ((std::size_t)5, turn.size());
    EXPECT_NEAR(170., turn.front(), kTolerance);
    EXPECT_NEAR(190., turn.back(), kTolerance);
    for (std::size_t i = 1; i < turn.size(); ++i) {
        EXPECT_GT(turn[i], turn[i - 1]) << i;
        EXPECT_LT(turn[i] - turn[i - 1], 20.) << i;
    }
    for (const char* axis : { "rotate_x", "rotate_z" }) {
        for (double sample : samplesOf(set, axis)) {
            EXPECT_NEAR(0., sample, kTolerance) << axis;
        }
    }
}

TEST_F(CurveNetCameraTest, FileCamera)
{
    const NodePtr camera = create(PLUGINID_NATRON_USDCAMERA, getApp()->getProject(), "Cam");
    ASSERT_TRUE(bool(camera));
    KnobFile* const file = dynamic_cast<KnobFile*>(camera->getKnobByName(kUSDCameraParamFile).get());
    KnobBool* const readFromFile = dynamic_cast<KnobBool*>(camera->getKnobByName(kUSDCameraParamReadFromFile).get());
    ASSERT_TRUE(file && readFromFile);
    file->setValue(std::string(kTrackedCamera));
    readFromFile->setValue(true);

    const NodePtr reader = createReader("Cam", 1., 10.);
    ASSERT_TRUE(bool(reader));
    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(reader, &set, &error)) << error;

    // The file is in meters and its focal length in tenths of a meter: 0.35 is 35 mm at
    // frame 1 and 0.5 is 50 mm at frame 10.
    const std::vector<double> focal = samplesOf(set, "focalLength");
    ASSERT_EQ((std::size_t)10, focal.size());
    EXPECT_NEAR(35., focal.front(), kTolerance);
    EXPECT_NEAR(50., focal.back(), kTolerance);
    EXPECT_NEAR(36., firstOf(set, "horizontalAperture"), kTolerance);
    EXPECT_NEAR(1000., firstOf(set, "far"), kTolerance);
    // The flattened parent transform of the file camera is part of its world transform.
    EXPECT_NEAR(1. + 10. * 0.5, firstOf(set, "translate_x"), kTolerance);
    EXPECT_NEAR(3. + 10. * std::sqrt(3.) / 2., firstOf(set, "translate_z"), kTolerance);
}

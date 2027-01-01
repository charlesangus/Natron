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

#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QString>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Format.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetProject.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING

namespace {
const int kWidth = 1920;
const int kHeight = 1080;
const double kPixel = 1.;
const double kTolerance = 1e-6;
} // namespace

class CurveNetProjectTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        const ProjectPtr project = getApp()->getProject();
        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kWidth, kHeight, "curveNetProjectHD", 1.));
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

    // A camera at the origin looking down -Z through the default 50 mm lens on a 36 x 24 mm
    // aperture, and a Project node in a network of its own reading it.
    void createScene(NodePtr* camera,
                     NodePtr* projector)
    {
        *camera = create(PLUGINID_NATRON_USDCAMERA, getApp()->getProject(), "Cam");
        const NodePtr network = create(PLUGINID_NATRON_CURVENETWORK, getApp()->getProject(), "Net");
        ASSERT_TRUE(*camera && network);
        *projector = create(PLUGINID_CURVE_PROJECT, std::dynamic_pointer_cast<NodeCollection>(network->getEffectInstance()), "Projector");
        ASSERT_TRUE(effectOf(*projector) != nullptr);
        KnobString* const source = dynamic_cast<KnobString*>(effectOf(*projector)->getAttributeKnob(kCurveNetCameraParamSource).get());
        ASSERT_TRUE(source != nullptr);
        source->setValue("Cam");
        for (int i = 0; i < 20; ++i) {
            QCoreApplication::processEvents();
        }
    }

    static CurveNetProject* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<CurveNetProject*>(node->getEffectInstance().get()) : nullptr;
    }

    // Frames 1 to 3, a sample per frame.
    static CurveNetCookSettings threeFrames()
    {
        CurveNetCookSettings settings;
        settings.startFrame = 1.;
        settings.endFrame = 3.;
        settings.sampleRate = 24.;
        settings.fps = 24.;
        std::string error;
        EXPECT_TRUE(CurveNetNode::checkCookSettings(&settings, &error)) << error;
        EXPECT_EQ((std::size_t)3, settings.sampleCount);

        return settings;
    }

    // The curves p_x, p_y and p_z through points, one a frame, and a curve named other.
    static CurveNetSampleSetConstPtr pointsAt(const CurveNetCookSettings& settings,
                                              const std::vector<std::array<double, 3>>& points)
    {
        const CurveNetCookContext context(settings);
        const std::shared_ptr<CurveNetSampleSet> set = std::make_shared<CurveNetSampleSet>();
        const char* const names[] = { "p_x", "p_y", "p_z" };
        for (int axis = 0; axis < 3; ++axis) {
            CurveNetDescription description = context.describeCurve(names[axis]);
            for (const std::array<double, 3>& point : points) {
                description.samples.push_back(point[axis]);
            }
            std::string error;
            EXPECT_TRUE(set->addCurve(std::move(description), &error)) << error;
        }
        CurveNetDescription other = context.describeCurve("other");
        other.samples.assign(points.size(), 7.);
        std::string error;
        EXPECT_TRUE(set->addCurve(std::move(other), &error)) << error;

        return set;
    }

    static std::vector<double> samplesOf(const CurveNetSampleSet& set,
                                         const std::string& name)
    {
        const auto* const curve = set.find(name);

        return curve ? curve->samples() : std::vector<double>();
    }

    // Where the default camera at (cameraX, 0, 0) shows point under the Expand fit: the
    // 24 mm aperture height is kept and its width grows to the format's.
    static std::array<double, 2> expected(const std::array<double, 3>& point,
                                          double cameraX = 0.)
    {
        const double focal = 50.;
        const double height = 24.;
        const double width = height * kWidth / kHeight;
        const double distance = -point[2];
        const double u = 0.5 + focal * (point[0] - cameraX) / (distance * width);
        const double v = 0.5 + focal * point[1] / (distance * height);

        return { u * kWidth, v * kHeight };
    }
};

TEST_F(CurveNetProjectTest, MatchesOverlayProjectionWithinPixel)
{
    NodePtr camera, projector;
    createScene(&camera, &projector);
    ASSERT_TRUE(effectOf(projector) != nullptr);
    KnobChoice* const fitMode = dynamic_cast<KnobChoice*>(effectOf(projector)->getAttributeKnob(kCurveNetProjectParamFitMode).get());
    ASSERT_TRUE(fitMode != nullptr);
    EXPECT_EQ((int)CurveNetProjectFitMode::Expand, fitMode->getValue());

    const std::vector<std::array<double, 3>> points = { { { 0., 0., -10. } }, { { 1., 0.5, -10. } }, { { -2., -1., -20. } } };
    const CurveNetCookSettings settings = threeFrames();
    const CurveNetCookContext context(settings, { pointsAt(settings, points) });
    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(effectOf(projector)->cook(context, &set, &error)) << error;

    EXPECT_EQ(nullptr, set.find("p_z"));
    const std::vector<double> xs = samplesOf(set, "p_x");
    const std::vector<double> ys = samplesOf(set, "p_y");
    const std::vector<double> depths = samplesOf(set, "p_depth");
    ASSERT_EQ((std::size_t)3, xs.size());
    ASSERT_EQ((std::size_t)3, ys.size());
    ASSERT_EQ((std::size_t)3, depths.size());
    for (std::size_t i = 0; i < points.size(); ++i) {
        const std::array<double, 2> pixel = expected(points[i]);
        EXPECT_NEAR(pixel[0], xs[i], kPixel) << i;
        EXPECT_NEAR(pixel[1], ys[i], kPixel) << i;
        EXPECT_NEAR(-points[i][2], depths[i], kTolerance) << i;
    }
    EXPECT_EQ(std::vector<double>(3, 7.), samplesOf(set, "other"));
}

TEST_F(CurveNetProjectTest, ReplacesExistingDepth)
{
    NodePtr camera, projector;
    createScene(&camera, &projector);
    ASSERT_TRUE(effectOf(projector) != nullptr);

    const std::vector<std::array<double, 3>> points = { { { 0., 0., -10. } }, { { 1., 0.5, -10. } }, { { -2., -1., -20. } } };
    const CurveNetCookSettings settings = threeFrames();
    const CurveNetSampleSetConstPtr base = pointsAt(settings, points);
    const std::shared_ptr<CurveNetSampleSet> input = std::make_shared<CurveNetSampleSet>();
    const CurveNetCookContext describer(settings);
    std::string error;
    CurveNetDescription stale = describer.describeCurve("p_depth");
    stale.samples.assign(points.size(), -1.);
    ASSERT_TRUE(input->addCurve(std::move(stale), &error)) << error;
    for (std::size_t c = 0; c < base->curveCount(); ++c) {
        CurveNetDescription description = describer.describeCurve(base->curve(c).name());
        description.samples = base->curve(c).samples();
        ASSERT_TRUE(input->addCurve(std::move(description), &error)) << error;
    }

    const CurveNetCookContext context(settings, { input });
    CurveNetSampleSet set;
    ASSERT_TRUE(effectOf(projector)->cook(context, &set, &error)) << error;

    const std::vector<double> depths = samplesOf(set, "p_depth");
    ASSERT_EQ((std::size_t)3, depths.size());
    for (std::size_t i = 0; i < points.size(); ++i) {
        EXPECT_NEAR(-points[i][2], depths[i], kTolerance) << i;
    }
    EXPECT_EQ(std::vector<double>(3, 7.), samplesOf(set, "other"));
}

TEST_F(CurveNetProjectTest, BehindCameraWarns)
{
    NodePtr camera, projector;
    createScene(&camera, &projector);
    ASSERT_TRUE(effectOf(projector) != nullptr);

    const std::vector<std::array<double, 3>> points = { { { 0., 0., -10. } }, { { 0., 0., 10. } }, { { 1., 0.5, -10. } } };
    const CurveNetCookSettings settings = threeFrames();
    std::vector<std::string> warnings;
    const CurveNetCookContext context(settings, { pointsAt(settings, points) }, nullptr, nullptr, [&warnings](const std::string& text) {
        warnings.push_back(text);
    });
    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(effectOf(projector)->cook(context, &set, &error)) << error;

    ASSERT_EQ((std::size_t)1, warnings.size());
    EXPECT_NE(std::string::npos, warnings.front().find("p is behind the camera")) << warnings.front();
    const std::vector<double> xs = samplesOf(set, "p_x");
    const std::vector<double> depths = samplesOf(set, "p_depth");
    ASSERT_EQ((std::size_t)3, xs.size());
    ASSERT_EQ((std::size_t)3, depths.size());
    // The point behind holds the position before it.
    EXPECT_NEAR(xs[0], xs[1], kTolerance);
    EXPECT_NEAR(expected(points[2])[0], xs[2], kPixel);
    EXPECT_NEAR(-10., depths[1], kTolerance);
}

TEST_F(CurveNetProjectTest, AnimatedCamera)
{
    NodePtr camera, projector;
    createScene(&camera, &projector);
    ASSERT_TRUE(effectOf(projector) != nullptr);
    KnobDouble* const translate = dynamic_cast<KnobDouble*>(camera->getKnobByName(kSceneParamTranslate).get());
    ASSERT_TRUE(translate != nullptr);
    translate->setValueAtTime(1., 0., ViewSpec::all(), 0);
    translate->setValueAtTime(3., 2., ViewSpec::all(), 0);

    const std::array<double, 3> still { { 0., 0., -10. } };
    const CurveNetCookSettings settings = threeFrames();
    const CurveNetCookContext context(settings, { pointsAt(settings, { still, still, still }) });
    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(effectOf(projector)->cook(context, &set, &error)) << error;

    const std::vector<double> xs = samplesOf(set, "p_x");
    ASSERT_EQ((std::size_t)3, xs.size());
    EXPECT_NEAR(expected(still, 0.)[0], xs[0], kPixel);
    EXPECT_NEAR(expected(still, 2.)[0], xs[2], kPixel);
    // The camera moves right, so the still point moves left.
    EXPECT_LT(xs[1], xs[0]);
    EXPECT_LT(xs[2], xs[1]);
    for (double y : samplesOf(set, "p_y")) {
        EXPECT_NEAR(kHeight / 2., y, kPixel);
    }
}

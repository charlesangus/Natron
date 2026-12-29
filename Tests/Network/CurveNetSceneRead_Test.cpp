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
#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QElapsedTimer>
#include <QString>
#include <QThread>

#include "BaseTest.h"
#include "GeoRenderTestEffect.h"
#include "SceneTestEffect.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSceneRead.h"
#include "Engine/Nodes/Scene/GeoCameraProjection.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_USING

namespace {
const double kFrame = 1.;
// Far longer than the cancel may take, so that only the cancel ends the evaluation in time.
const qint64 kSlowEvaluationMs = 20000;
const qint64 kPromptCancelMs = 100;
} // namespace

class CurveNetSceneRead
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        sceneTestSourceHook() = std::function<void()>();
        geoRenderTestTriangleHook() = std::function<void()>();
        geoRenderTestTriangleError().clear();
        appPTR->clearAllCaches();
    }

    virtual void TearDown() OVERRIDE
    {
        sceneTestSourceHook() = std::function<void()>();
        geoRenderTestTriangleHook() = std::function<void()>();
        geoRenderTestTriangleError().clear();
        appPTR->clearAllCaches();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr makeNode(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));
        EXPECT_TRUE(bool(node)) << pluginID;

        return node;
    }

    static CurveNetCookContext contextWith(const std::shared_ptr<const std::atomic<bool>>& cancelled = nullptr)
    {
        return CurveNetCookContext(CurveNetCookSettings(), {}, cancelled);
    }
};

TEST_F(CurveNetSceneRead, EvaluatesCameraScene)
{
    const NodePtr camera = makeNode(PLUGINID_NATRON_USDCAMERA);
    ASSERT_TRUE(bool(camera));
    const KnobDoublePtr translate = std::dynamic_pointer_cast<KnobDouble>(camera->getKnobByName(kSceneParamTranslate));
    ASSERT_TRUE(bool(translate));
    translate->setValue(3., ViewSpec::all(), 0);
    translate->setValue(7., ViewSpec::all(), 2);

    ScenePayload scene;
    std::string error;
    ASSERT_TRUE(readCurveNetScene(camera, kFrame, contextWith(), &scene, &error)) << error;
    EXPECT_FALSE(scene.isEmpty());

    const std::vector<std::string> paths = GeoCameraProjection::cameraPaths(scene);
    ASSERT_EQ(1u, paths.size());

    std::array<double, 16> cameraToWorld {};
    std::array<double, 16> cameraToFrame {};
    std::string usedPath;
    ASSERT_TRUE(GeoCameraProjection::cameraMatrices(scene, paths[0], kFrame, getApp()->getProjectFrameRate(), 1., 0, &cameraToWorld, &cameraToFrame, &usedPath, &error)) << error;
    EXPECT_EQ(paths[0], usedPath);
    // Row vectors: the translation is the last row.
    EXPECT_NEAR(3., cameraToWorld[12], 1e-9);
    EXPECT_NEAR(0., cameraToWorld[13], 1e-9);
    EXPECT_NEAR(7., cameraToWorld[14], 1e-9);
}

TEST_F(CurveNetSceneRead, EvaluatesGeometry)
{
    const NodePtr triangle = makeNode(kTestPluginIDGeoRenderTriangle);
    ASSERT_TRUE(bool(triangle));

    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_TRUE(readCurveNetGeometry(triangle, kFrame, contextWith(), &detail, &error)) << error;
    ASSERT_TRUE(bool(detail));
    ASSERT_EQ(3, detail->pointCount());
    const std::array<std::array<double, 3>, 3> expected = geoRenderTestTrianglePoints();
    for (GeoIndex i = 0; i < 3; ++i) {
        const std::array<double, 3> p = detail->pointPosition(detail->pointMap().offsetFromIndex(i));
        for (int c = 0; c < 3; ++c) {
            EXPECT_DOUBLE_EQ(expected[i][c], p[c]) << "point " << i;
        }
    }
}

TEST_F(CurveNetSceneRead, FailureNamesTheSource)
{
    const NodePtr triangle = makeNode(kTestPluginIDGeoRenderTriangle);
    const NodePtr camera = makeNode(PLUGINID_NATRON_USDCAMERA);
    ASSERT_TRUE(bool(triangle));
    ASSERT_TRUE(bool(camera));

    ScenePayload scene;
    std::string error;
    EXPECT_FALSE(readCurveNetScene(triangle, kFrame, contextWith(), &scene, &error));
    EXPECT_NE(std::string::npos, error.find(triangle->getFullyQualifiedName())) << error;

    GeoDetailConstPtr detail;
    error.clear();
    EXPECT_FALSE(readCurveNetGeometry(camera, kFrame, contextWith(), &detail, &error));
    EXPECT_NE(std::string::npos, error.find(camera->getFullyQualifiedName())) << error;

    geoRenderTestTriangleError() = "the triangle was told to fail";
    error.clear();
    EXPECT_FALSE(readCurveNetGeometry(triangle, kFrame, contextWith(), &detail, &error));
    EXPECT_NE(std::string::npos, error.find(triangle->getFullyQualifiedName())) << error;
    EXPECT_NE(std::string::npos, error.find("the triangle was told to fail")) << error;
}

TEST_F(CurveNetSceneRead, CancelWithin100ms)
{
    const NodePtr slow = makeNode(kTestPluginIDSceneSource);
    ASSERT_TRUE(bool(slow));
    const EffectInstancePtr effect = slow->getEffectInstance();

    std::atomic<bool> evaluating(false);
    sceneTestSourceHook() = [&evaluating, effect]() {
        evaluating = true;
        QElapsedTimer timer;
        timer.start();
        while (!effect->aborted() && (timer.elapsed() < kSlowEvaluationMs)) {
            QThread::msleep(5);
        }
    };

    const std::shared_ptr<std::atomic<bool>> cancelled = std::make_shared<std::atomic<bool>>(false);
    QElapsedTimer cancelling;
    std::atomic<bool> cancelSent(false);
    std::thread canceller([&evaluating, &cancelled, &cancelling, &cancelSent]() {
        QElapsedTimer started;
        started.start();
        while (!evaluating && (started.elapsed() < kSlowEvaluationMs)) {
            QThread::msleep(1);
        }
        cancelling.start();
        cancelSent = true;
        *cancelled = true;
    });

    ScenePayload scene;
    std::string error;
    const bool done = readCurveNetScene(slow, kFrame, contextWith(cancelled), &scene, &error);
    // Only the cancel's latency is measured, not the wait for the evaluation to start.
    const qint64 elapsed = cancelSent ? cancelling.elapsed() : -1;
    canceller.join();

    EXPECT_TRUE(evaluating.load()) << "the evaluation never started";
    EXPECT_FALSE(done);
    EXPECT_EQ(std::string(), error) << "a cancel is not an error";
    EXPECT_GE(elapsed, 0);
    EXPECT_LT(elapsed, kPromptCancelMs);
}

TEST_F(CurveNetSceneRead, CancelStopsGeometry)
{
    const NodePtr slow = makeNode(kTestPluginIDGeoRenderTriangle);
    ASSERT_TRUE(bool(slow));
    const EffectInstancePtr effect = slow->getEffectInstance();

    std::atomic<bool> evaluating(false);
    geoRenderTestTriangleHook() = [&evaluating, effect]() {
        evaluating = true;
        QElapsedTimer timer;
        timer.start();
        while (!effect->aborted() && (timer.elapsed() < kSlowEvaluationMs)) {
            QThread::msleep(5);
        }
    };

    const std::shared_ptr<std::atomic<bool>> cancelled = std::make_shared<std::atomic<bool>>(false);
    std::thread canceller([&evaluating, &cancelled]() {
        QElapsedTimer started;
        started.start();
        while (!evaluating && (started.elapsed() < kSlowEvaluationMs)) {
            QThread::msleep(1);
        }
        *cancelled = true;
    });

    QElapsedTimer total;
    total.start();
    GeoDetailConstPtr detail;
    std::string error;
    const bool done = readCurveNetGeometry(slow, kFrame, contextWith(cancelled), &detail, &error);
    canceller.join();

    EXPECT_TRUE(evaluating.load()) << "the evaluation never started";
    EXPECT_FALSE(done);
    EXPECT_EQ(std::string(), error) << "a cancel is not an error";
    // The abort reached the evaluation: it did not run its course.
    EXPECT_LT(total.elapsed(), kSlowEvaluationMs);
}

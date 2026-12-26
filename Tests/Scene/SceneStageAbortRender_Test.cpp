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

#include <atomic>
#include <chrono>
#include <exception>
#include <list>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "NativeParity.h"
#include "RenderBothWays.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDProject3D.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Transform/LensDistortion.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/ScenePayload.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"
#include "Tests/Scene/SlowScenePayloads.h"

NATRON_NAMESPACE_USING

namespace {
using namespace SlowSceneTest;

const int kWidth = 64;
const int kHeight = 48;
// Longer than the quick builds a render starts before the slow one (the settings prim's, with no
// payload loaded), so that the abort lands in the build of the whole scene.
const std::chrono::milliseconds kBuildRunning(100);

// How a render went that was aborted once a stage build had been running for kBuildRunning.
struct AbortOutcome {
    // Whether the abort came before the render returned; a render that builds no stage on a
    // worker composes on its own thread, and never sees one.
    bool abortedFirst = false;
    long long latencyMs = 0;
    std::size_t buildingAtReturn = 0;
    EffectInstance::RenderRoIRetCode code = EffectInstance::eRenderRoIRetCodeOk;
};
} // namespace

class SceneStageAbortRenderTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ASSERT_TRUE(_dir.isValid());
        SceneQueryPool::instance().releaseIdle();
        ProjectPtr project = getApp()->getProject();
        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kWidth, kHeight, "sceneStageAbort64x48", 1.));
    }

    virtual void TearDown() OVERRIDE
    {
        // The abandoned build goes on after the render returns, and must end before the app does.
        EXPECT_TRUE(waitUntil([]() { return SceneQueryPool::instance().getNumBuilding() == 0; })) << "the abandoned build never finished";
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    // A USDRead of the slow scene, written to this test's own directory so that no stage of an
    // earlier test composes it already.
    NodePtr createSlowReader()
    {
        const SlowPayloads& slow = SlowPayloads::get();
        EXPECT_GE(toMs(slow.composeTime), kMinCompose.count()) << slow.describe();
        const std::string path = slow.writeFiles(_dir.path().toStdString());
        EXPECT_FALSE(path.empty()) << "the slow scene could not be written";
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        KnobFile* file = reader ? dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get()) : nullptr;
        if (path.empty() || !file) {
            ADD_FAILURE() << "USDRead is not registered or has no file knob";

            return NodePtr();
        }
        file->setValue(path);

        return reader;
    }

    static EffectInstance::RenderRoIRetCode renderAbortable(const NodePtr& node,
                                                            const AbortableRenderInfoPtr& abortInfo)
    {
        const RectI roi(0, 0, kWidth, kHeight);
        FrameRequestMap request;
        ParallelRenderArgsSetter frameRenderArgs(1.,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 abortInfo,
                                                 node,
                                                 0 /*textureIndex*/,
                                                 node->getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());
        const EffectInstancePtr effect = node->getEffectInstance();
        const RectD canonicalWindow = roi.toCanonical_noClipping(0, effect->getTimeInvariantMetadata()->getPixelAspectRatio(-1));
        if (EffectInstance::computeRequestPass(1., ViewIdx(0), 0, canonicalWindow, node, request) == eStatusFailed) {
            return EffectInstance::eRenderRoIRetCodeFailed;
        }
        frameRenderArgs.updateNodesRequest(request);
        EffectInstance::RenderRoIArgs args(1.,
                                           RenderScale::fromMipmapLevel(0),
                                           0 /*mipmapLevel*/,
                                           ViewIdx(0),
                                           true /*byPassCache*/,
                                           roi,
                                           RectD(),
                                           std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()),
                                           eImageBitDepthFloat,
                                           false /*calledFromGetImage*/,
                                           0 /*caller*/,
                                           eStorageModeRAM,
                                           1.);
        std::map<ImageLayerDesc, ImagePtr> planes;
        try {
            return effect->renderRoI(args, &planes);
        } catch (const std::exception&) {
            return EffectInstance::eRenderRoIRetCodeFailed;
        }
    }

    // Renders node, aborting it once a stage build has been running for kBuildRunning.
    static AbortOutcome renderAbortedDuringBuild(const NodePtr& node)
    {
        const AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        std::atomic<bool> returned(false);
        std::atomic<bool> fired(false);
        Clock::time_point firedAt;
        std::thread watcher([&]() {
            bool seen = false;
            Clock::time_point since;
            while (!returned.load()) {
                const Clock::time_point now = Clock::now();
                if (SceneQueryPool::instance().getNumBuilding() == 0) {
                    seen = false;
                } else if (!seen) {
                    seen = true;
                    since = now;
                } else if (now - since >= kBuildRunning) {
                    firedAt = now;
                    abortInfo->setAborted();
                    fired.store(true);

                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });
        AbortOutcome outcome;
        outcome.code = renderAbortable(node, abortInfo);
        const Clock::time_point returnedAt = Clock::now();
        outcome.buildingAtReturn = SceneQueryPool::instance().getNumBuilding();
        returned.store(true);
        watcher.join();
        outcome.abortedFirst = fired.load();
        if (outcome.abortedFirst) {
            outcome.latencyMs = toMs(returnedAt - firedAt);
        }

        return outcome;
    }

    static void expectNoError(const NodePtr& node)
    {
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);
        EXPECT_TRUE(message.isEmpty() || (type != (int)eMessageTypeError)) << node->getScriptName() << " posted: " << message.toStdString();
    }

    QTemporaryDir _dir;
};

class USDRender_StageAbort
    : public SceneStageAbortRenderTest {
};

class LensDistortion_StageAbort
    : public SceneStageAbortRenderTest {
};

// A render aborted while the stage of its scene is built returns within the bound, with no error
// posted, rather than waiting the compose out.
TEST_F(USDRender_StageAbort, AbortWhileComposingReturnsPromptly)
{
    NodePtr reader = createSlowReader();
    NodePtr render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_TRUE(reader != nullptr);
    ASSERT_TRUE(render != nullptr);
    connectNodes(reader, render, 0, true);

    const AbortOutcome outcome = renderAbortedDuringBuild(render);

    ASSERT_TRUE(outcome.abortedFirst) << "the render returned without waiting on a stage build: " << SlowPayloads::get().describe();
    EXPECT_LE(outcome.latencyMs, kCancelBound.count()) << "the render returned " << outcome.latencyMs << " ms after the abort";
    EXPECT_GE(outcome.buildingAtReturn, 1u) << "the build was over before the render returned: " << SlowPayloads::get().describe();
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, outcome.code);
    expectNoError(render);
}

// A Scene-sourced lens aborted while the camera's stage is built returns within the bound, posts
// no error and leaves no failure cached: once the build is done the lens resolves.
TEST_F(LensDistortion_StageAbort, AbortWhileComposingReturnsPromptly)
{
    NodePtr source = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    NodePtr reader = createSlowReader();
    NodePtr lens = createNode(QString::fromUtf8(PLUGINID_NATRON_LENSDISTORTION), PLUGIN_MAJOR_NATRON_LENSDISTORTION);
    ASSERT_TRUE(source != nullptr);
    ASSERT_TRUE(reader != nullptr);
    ASSERT_TRUE(lens != nullptr);
    connectNodes(source, lens, kLensDistortionInputSource, true);
    connectNodes(reader, lens, kLensDistortionInputScene, true);
    ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamModelSource, std::string(kLensDistortionModelSourceScene)));
    ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamCameraPath, std::string("/World/Cam")));

    const AbortOutcome outcome = renderAbortedDuringBuild(lens);

    ASSERT_TRUE(outcome.abortedFirst) << "the render returned without waiting on a stage build: " << SlowPayloads::get().describe();
    EXPECT_LE(outcome.latencyMs, kCancelBound.count()) << "the render returned " << outcome.latencyMs << " ms after the abort";
    EXPECT_GE(outcome.buildingAtReturn, 1u) << "the build was over before the render returned: " << SlowPayloads::get().describe();
    expectNoError(lens);

    ASSERT_TRUE(waitUntil([]() { return SceneQueryPool::instance().getNumBuilding() == 0; })) << "the abandoned build never finished";
    std::vector<RenderedPlane> planes;
    std::string error;
    EXPECT_TRUE(renderNodePlanesDirect(lens, 1., ViewIdx(0), 0, RectI(0, 0, kWidth, kHeight), std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), &planes, &error))
        << error;
    expectNoError(lens);
}

// A lens whose camera is missing from the scene passes its Source through. A render aborted while
// that scene composes cannot tell, and what it answers must not outlive it: once the build is done
// the lens is an identity of its Source.
TEST_F(LensDistortion_StageAbort, AbortWhileComposingKeepsNoIdentityAnswer)
{
    NodePtr source = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    NodePtr reader = createSlowReader();
    NodePtr lens = createNode(QString::fromUtf8(PLUGINID_NATRON_LENSDISTORTION), PLUGIN_MAJOR_NATRON_LENSDISTORTION);
    ASSERT_TRUE(source != nullptr);
    ASSERT_TRUE(reader != nullptr);
    ASSERT_TRUE(lens != nullptr);
    connectNodes(source, lens, kLensDistortionInputSource, true);
    connectNodes(reader, lens, kLensDistortionInputScene, true);
    ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamModelSource, std::string(kLensDistortionModelSourceScene)));
    ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamCameraPath, std::string("/World/NoSuchCam")));

    const AbortOutcome outcome = renderAbortedDuringBuild(lens);

    ASSERT_TRUE(outcome.abortedFirst) << "the render returned without waiting on a stage build: " << SlowPayloads::get().describe();
    ASSERT_TRUE(waitUntil([]() { return SceneQueryPool::instance().getNumBuilding() == 0; })) << "the abandoned build never finished";

    const EffectInstancePtr effect = lens->getEffectInstance();
    double inputTime = 0.;
    ViewIdx inputView(0);
    int inputNb = -1;
    EXPECT_TRUE(effect->isIdentity_public(true, effect->getRenderHash(), 1., RenderScale::identity, RectI(0, 0, kWidth, kHeight), ViewIdx(0), &inputTime, &inputView, &inputNb));
    EXPECT_EQ(kLensDistortionInputSource, inputNb);
}

class USDProject3D_StageAbort
    : public SceneStageAbortRenderTest {
};

// A render aborted while the projector's camera stage is built returns within the bound, and the
// projector posts no error and keeps no failure: once the build is done its scene evaluates.
TEST_F(USDProject3D_StageAbort, AbortWhileComposingTheCameraReturnsPromptly)
{
    NodePtr plate = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    NodePtr reader = createSlowReader();
    NodePtr projector = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPROJECT3D));
    NodePtr render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_TRUE(plate != nullptr);
    ASSERT_TRUE(reader != nullptr);
    ASSERT_TRUE(projector != nullptr);
    ASSERT_TRUE(render != nullptr);
    connectNodes(plate, projector, kUSDProject3DInputImage, true);
    connectNodes(reader, projector, kUSDProject3DInputCamera, true);
    ASSERT_TRUE(setKnobValue(projector, kUSDProject3DParamCameraPath, std::string("/World/Cam")));
    connectNodes(projector, render, 0, true);

    const AbortOutcome outcome = renderAbortedDuringBuild(render);

    ASSERT_TRUE(outcome.abortedFirst) << "the render returned without waiting on a stage build: " << SlowPayloads::get().describe();
    EXPECT_LE(outcome.latencyMs, kCancelBound.count()) << "the render returned " << outcome.latencyMs << " ms after the abort";
    EXPECT_GE(outcome.buildingAtReturn, 1u) << "the build was over before the render returned: " << SlowPayloads::get().describe();
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, outcome.code);
    expectNoError(projector);
    expectNoError(render);

    ASSERT_TRUE(waitUntil([]() { return SceneQueryPool::instance().getNumBuilding() == 0; })) << "the abandoned build never finished";
    ScenePayload payload;
    std::string error;
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, projector->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error)) << error;
    expectNoError(projector);
}

class SceneStageAbort_InheritedScope
    : public SceneStageAbortRenderTest {
};

// Work in a scope lent by a nested render is done for the enclosing render too, so it sees that
// render abort.
TEST_F(SceneStageAbort_InheritedScope, AnInnerScopeSeesTheEnclosingRendersAbort)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(node != nullptr);
    const EffectInstancePtr effect = node->getEffectInstance();
    const AbortableRenderInfoPtr outer = AbortableRenderInfo::create(true, 0);
    const AbortableRenderInfoPtr inner = AbortableRenderInfo::create(true, 0);
    bool beforeAbort = true;
    bool inInner = false;
    bool inOuter = false;
    bool outside = true;

    // Not an AbortableThread, as a pool thread is not.
    std::thread worker([&]() {
        {
            const EffectInstance::InheritedAbortScope outerScope(false, outer, EffectInstancePtr());
            {
                const EffectInstance::InheritedAbortScope innerScope(false, inner, EffectInstancePtr());
                beforeAbort = effect->aborted();
                outer->setAborted();
                inInner = effect->aborted();
            }
            inOuter = effect->aborted();
        }
        outside = effect->aborted();
    });
    worker.join();

    EXPECT_FALSE(beforeAbort);
    EXPECT_TRUE(inInner);
    EXPECT_TRUE(inOuter);
    EXPECT_FALSE(outside);
}
